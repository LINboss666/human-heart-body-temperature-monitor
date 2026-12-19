#include "temperature.h"

#include <stddef.h>

#include "app_config.h"
#include "ysi400_pa1.h"

/*
 * Decimation of the temperature channel out of the 1 kHz stream. A plain
 * integer accumulator over TEMP_AVERAGE_WINDOW samples is enough: 100 x 4095
 * fits comfortably in 32 bits, and averaging is what a slow-moving body
 * temperature wants. One window completes every 100 ms, which is the update
 * cadence required for the display (and is also the fault-confirm time base).
 */
static uint32_t      s_sum;
static uint16_t      s_count;
static temperature_t s_out;

/*
 * The streaks below count AVERAGED WINDOWS, not samples: they are only touched
 * after the TEMP_AVERAGE_WINDOW guard in temperature_feed() lets a reading
 * through, so one step is TEMP_UPDATE_PERIOD_MS long. The confirm counts are
 * named _WINDOWS_ to keep that unit in the identifier, and the two assertions
 * below hold the derivation honest: the window must be a whole number of
 * milliseconds and must stay inside the 500 ms course requirement.
 */
typedef char temp_update_period_is_whole_ms[
    ((uint32_t)TEMP_AVERAGE_WINDOW * 1000U % (uint32_t)ADC_SAMPLE_RATE_HZ) == 0U
    ? 1 : -1];
typedef char temp_update_period_meets_the_500ms_requirement[
    TEMP_UPDATE_PERIOD_MS <= 500U ? 1 : -1];
typedef char temp_update_period_is_100ms[
    TEMP_UPDATE_PERIOD_MS == 100U ? 1 : -1];

static uint16_t      s_open_streak;
static uint16_t      s_short_streak;
static uint16_t      s_ok_streak;
static int16_t       s_low_centi  = TEMP_CENTI_LOW_DEFAULT;
static int16_t       s_high_centi = TEMP_CENTI_HIGH_DEFAULT;

/* Moving average of the converted temperature (0.01 C units). */
static int16_t       s_ma_buf[TEMP_MOVING_AVERAGE_POINTS];
static uint8_t       s_ma_head;
static uint8_t       s_ma_fill;
static int32_t       s_ma_sum;

/* Last raw (unfiltered) code, kept for the debug view. */
static uint16_t      s_raw_code;
static uint16_t      s_filtered_code;

/* Display value with dead-band. s_shown_centi only moves once the moving
 * average leaves it by TEMP_DISPLAY_HYSTERESIS_CENTI, so steady-state noise
 * cannot flicker the last displayed digit. Reset on init and on a fault so a
 * re-inserted probe shows its first healthy reading at once. */
static int16_t       s_shown_centi;
static bool          s_shown_valid;

/* ------------------------------------------------------------- conversion */

/**
 * Convert an averaged code into hundredths of a degree.
 *
 * The shipping model is the PA1 10-point table 34.0..42.5 C (ysi400_pa1.h). The legacy
 * netlist model, the linear placeholder and the uncalibrated build are kept so
 * the corresponding host tests still execute those branches.
 */
static bool TemperatureConvert(uint16_t code, int16_t *centi_out)
{
    switch (TEMP_SENSOR_MODEL) {
    case TEMP_MODEL_ID_NTC_YSI400_PA1:
        return Ysi400Pa1Convert(code, centi_out);

    case TEMP_MODEL_ID_LINEAR_MV: {
        /* centi = (pin_mV - intercept_mV) * 100 / (slope_nV_per_cent / 1000) */
        int32_t mv = ADC_RAW_TO_MV(code);
        int32_t centi = ((mv - TEMP_LINEAR_INTERCEPT_MV) * 100000L)
                        / TEMP_LINEAR_SLOPE_NV_PER_CENTI;
        if (centi < TEMP_CENTI_MIN_VALID || centi > TEMP_CENTI_MAX_VALID) {
            return false;
        }
        *centi_out = (int16_t)centi;
        return true;
    }

    case TEMP_MODEL_ID_NTC_YSI400: {
        /* Legacy netlist-derived reverse transfer function (not the shipping
         * model): TEMP_OUT = G*SENSE - (G-1)*VREF, SENSE = VEXC*R/(R9+R). */
        int32_t tout = ((int32_t)code * (int32_t)VDDA_MV * 10)
                       / (int32_t)ADC_FULL_SCALE_CODES;          /* 0.1 mV */

        int32_t bias = ((int32_t)(TEMP_NTC_GAIN_MILLI - 1000U)
                        * (int32_t)TEMP_NTC_VREF_MV * 10) / 1000; /* 0.1 mV */

        int32_t sense = ((tout + bias) * 1000)
                        / (int32_t)TEMP_NTC_GAIN_MILLI;           /* 0.1 mV */

        int32_t vexc = (int32_t)TEMP_NTC_VEXC_MV * 10;            /* 0.1 mV */

        if (sense <= 0 || sense >= vexc) {
            return false;
        }

        {
            int32_t r_ntc = ((int32_t)TEMP_NTC_R9_MOHM * sense)
                            / (vexc - sense);
            uint16_t n = (uint16_t)(TEMP_NTC_TABLE_HIGH_C
                                    - TEMP_NTC_TABLE_LOW_C);
            uint16_t i;
            for (i = 0; i < n; i++) {
                if (r_ntc <= (int32_t)TEMP_NTC_R_OHM[i]
                    && r_ntc >= (int32_t)TEMP_NTC_R_OHM[i + 1]) {
                    int32_t d_total = (int32_t)TEMP_NTC_R_OHM[i]
                                      - (int32_t)TEMP_NTC_R_OHM[i + 1];
                    int32_t d_here  = (int32_t)TEMP_NTC_R_OHM[i] - r_ntc;
                    int32_t centi = ((int32_t)TEMP_NTC_TABLE_LOW_C + i) * 100
                                    + (d_here * 100) / d_total;
                    *centi_out = (int16_t)centi;
                    return true;
                }
            }
            if (r_ntc < (int32_t)TEMP_NTC_R_OHM[n]) {
                *centi_out = (int16_t)(TEMP_NTC_TABLE_HIGH_C * 100);
                return true;
            }
        }
        return false;
    }

    case TEMP_MODEL_ID_UNCALIBRATED:
    default:
        return false;
    }
}

/* ------------------------------------------------------------ moving avg */

static void ma_reset(void)
{
    uint8_t i;
    for (i = 0U; i < TEMP_MOVING_AVERAGE_POINTS; i++) {
        s_ma_buf[i] = 0;
    }
    s_ma_head = 0U;
    s_ma_fill = 0U;
    s_ma_sum = 0;
}

static int16_t ma_push(int16_t centi)
{
    if (s_ma_fill < TEMP_MOVING_AVERAGE_POINTS) {
        s_ma_sum += centi;
        s_ma_buf[s_ma_head] = centi;
        s_ma_fill++;
    } else {
        s_ma_sum -= s_ma_buf[s_ma_head];
        s_ma_buf[s_ma_head] = centi;
        s_ma_sum += centi;
    }
    s_ma_head = (uint8_t)((s_ma_head + 1U) % TEMP_MOVING_AVERAGE_POINTS);
    /* Rounded mean so the 0.01 C value is not biased downward. */
    return (int16_t)((s_ma_sum + (int32_t)(s_ma_fill / 2U)) / (int32_t)s_ma_fill);
}

/* --------------------------------------------------------------- service */

void temperature_init(void)
{
    s_sum = 0U;
    s_count = 0U;
    s_open_streak = 0U;
    s_short_streak = 0U;
    s_ok_streak = 0U;

    s_out.raw = 0U;
    s_out.mv = 0U;
    s_out.centi_c = 0;
    s_out.state = TEMP_UNCALIBRATED;
    s_out.valid = false;
    s_out.calibrated = (TEMP_SENSOR_MODEL != TEMP_MODEL_ID_UNCALIBRATED);
    s_out.probe_fault = false;
    s_out.updates = 0U;
    s_out.filtered_raw = 0U;
    s_out.c10 = 0;
    s_out.debug_enabled = false;

    s_raw_code = 0U;
    s_filtered_code = 0U;
    s_shown_centi = 0;
    s_shown_valid = false;
    ma_reset();
}

void temperature_feed(uint16_t adc_code)
{
    uint16_t avg;
    int16_t  centi = 0;
    bool     converted;
    bool     out_of_band;

    s_sum += adc_code;
    if (++s_count < TEMP_AVERAGE_WINDOW) {
        return;
    }
    avg = (uint16_t)(s_sum / TEMP_AVERAGE_WINDOW);
    s_sum = 0U;
    s_count = 0U;

    s_raw_code = adc_code;
    s_filtered_code = avg;
    s_out.raw = avg;
    s_out.filtered_raw = avg;
    s_out.mv = (uint16_t)ADC_RAW_TO_MV(avg);
    s_out.updates++;

    /* Probe presence. These thresholds are range tests, not a diagnosis, and
     * a fault has to repeat across TEMP_PROBE_FAULT_CONFIRM_WINDOWS averaged
     * windows before it is latched -- one window alone never changes the
     * reported state. */
    out_of_band = (avg >= TEMP_ADC_OPEN_THRESHOLD)
               || (avg <= TEMP_ADC_SHORT_THRESHOLD);
    if (avg >= TEMP_ADC_OPEN_THRESHOLD) {
        s_open_streak++;
        s_short_streak = 0U;
        s_ok_streak = 0U;
    } else if (avg <= TEMP_ADC_SHORT_THRESHOLD) {
        s_short_streak++;
        s_open_streak = 0U;
        s_ok_streak = 0U;
    } else {
        s_ok_streak++;
        s_open_streak = 0U;
        s_short_streak = 0U;
    }

    if (s_open_streak >= TEMP_PROBE_FAULT_CONFIRM_WINDOWS
        || s_short_streak >= TEMP_PROBE_FAULT_CONFIRM_WINDOWS) {
        s_out.probe_fault = true;
    } else if (s_ok_streak >= TEMP_PROBE_OK_CONFIRM_WINDOWS) {
        s_out.probe_fault = false;
    }

    converted = TemperatureConvert(avg, &centi);
    s_out.calibrated = (TEMP_SENSOR_MODEL != TEMP_MODEL_ID_UNCALIBRATED);

    if (!s_out.calibrated) {
        /* No invented number: the UI shows --.- and the PC sees valid = false. */
        s_out.centi_c = 0;
        s_out.c10 = 0;
        s_out.valid = false;
        s_out.state = TEMP_UNCALIBRATED;
        return;
    }

    /* An average at or beyond either probe threshold, or a code the table
     * cannot place, carries no temperature. Never clamp an out-of-range code
     * to 35.0 or 42.0 C: a clipped value looks like a measurement. */
    if (s_out.probe_fault || out_of_band || !converted) {
        s_out.centi_c = 0;
        s_out.c10 = 0;
        s_out.valid = false;
        s_out.state = TEMP_PROBE_FAULT;
        /* Drop the history so a re-inserted probe does not inherit old
         * readings, and show its first healthy value immediately. */
        ma_reset();
        s_shown_centi = 0;
        s_shown_valid = false;
        return;
    }

    /* Moving average over the converted readings, then dead-band, then 0.1 C
     * half-up rounding for the displayed tenth (36.45 -> 36.5). */
    {
        int16_t filt = ma_push(centi);
        if (!s_shown_valid) {
            s_shown_centi = filt;
            s_shown_valid = true;
        } else {
            int32_t delta = (int32_t)filt - (int32_t)s_shown_centi;
            if (delta >= (int32_t)TEMP_DISPLAY_HYSTERESIS_CENTI
                || delta <= -(int32_t)TEMP_DISPLAY_HYSTERESIS_CENTI) {
                s_shown_centi = filt;
            }
        }
        s_out.centi_c = s_shown_centi;
        s_out.c10 = (int16_t)(((int32_t)s_shown_centi + 5) / 10);
    }
    s_out.valid = true;
    if (s_out.centi_c < s_low_centi) {
        s_out.state = TEMP_LOW;
    } else if (s_out.centi_c > s_high_centi) {
        s_out.state = TEMP_HIGH;
    } else {
        s_out.state = TEMP_OK;
    }
}

void temperature_get(temperature_t *out)
{
    if (out == NULL) {
        return;
    }
    *out = s_out;
}

void temperature_set_alarm_bands(int16_t low_centi, int16_t high_centi)
{
    if (low_centi >= high_centi) {
        return;                       /* a reversed band would flag everything */
    }
    if (low_centi < TEMP_CENTI_MIN_VALID || high_centi > TEMP_CENTI_MAX_VALID) {
        return;
    }
    s_low_centi = low_centi;
    s_high_centi = high_centi;
}

void temperature_get_alarm_bands(int16_t *low_centi, int16_t *high_centi)
{
    if (low_centi != NULL) { *low_centi = s_low_centi; }
    if (high_centi != NULL) { *high_centi = s_high_centi; }
}

uint16_t temperature_raw_code(void)
{
    return s_raw_code;
}

uint16_t temperature_filtered_code(void)
{
    return s_filtered_code;
}

bool temperature_convert_debug(uint16_t adc_code, int16_t *centi_out, uint16_t *c10_out)
{
    int16_t centi;
    if (!TemperatureConvert(adc_code, &centi)) {
        return false;
    }
    if (centi_out != NULL) { *centi_out = centi; }
    if (c10_out != NULL)   { *c10_out = (uint16_t)(((int32_t)centi + 5) / 10); }
    return true;
}

void temperature_debug_set(bool enabled)
{
    s_out.debug_enabled = enabled;
}

bool temperature_debug_enabled(void)
{
    return s_out.debug_enabled;
}
