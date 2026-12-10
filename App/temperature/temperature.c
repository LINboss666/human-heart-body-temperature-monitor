#include "temperature.h"

#include <stddef.h>

#include "app_config.h"

/*
 * Decimation of the temperature channel out of the 1 kHz stream. A plain
 * integer accumulator over TEMP_AVERAGE_WINDOW samples is enough: 250 x 4095
 * fits comfortably in 32 bits, and averaging is what a slow-moving body
 * temperature wants. No median filter, because nothing here is impulsive - and
 * if the eventual front-end is, that belongs in temperature_calibration.h too.
 */
static uint32_t      s_sum;
static uint16_t      s_count;
static temperature_t s_out;

/*
 * The three streaks below count AVERAGED WINDOWS, not samples: they are only
 * touched after the TEMP_AVERAGE_WINDOW guard in temperature_feed() lets a
 * reading through, so one step is TEMP_UPDATE_PERIOD_MS long. The confirm counts
 * are named _WINDOWS_ to keep that unit in the identifier, and the two assertions
 * below hold the derivation honest: the window must be a whole number of
 * milliseconds and must stay inside the 500 ms course requirement, or the
 * timings stated in temperature_calibration.h stop being the real ones.
 */
typedef char temp_update_period_is_whole_ms[
    ((uint32_t)TEMP_AVERAGE_WINDOW * 1000U % (uint32_t)ADC_SAMPLE_RATE_HZ) == 0U
    ? 1 : -1];
typedef char temp_update_period_meets_the_500ms_requirement[
    TEMP_UPDATE_PERIOD_MS <= 500U ? 1 : -1];

static uint16_t      s_open_streak;
static uint16_t      s_short_streak;
static uint16_t      s_ok_streak;
static int16_t       s_low_centi  = TEMP_CENTI_LOW_DEFAULT;
static int16_t       s_high_centi = TEMP_CENTI_HIGH_DEFAULT;

/*
 * Convert an averaged code into hundredths of a degree.
 */
static bool TemperatureConvert(uint16_t code, int16_t *centi_out)
{
    switch (TEMP_SENSOR_MODEL) {
    case TEMP_MODEL_LINEAR_MV: {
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

    case TEMP_MODEL_NTC_YSI400: {
        /* Reverse the front-end transfer function, in integer units of 0.1 mV
         * so the ADC-code truncation does not pile up into a degree of error.
         *
         *   TEMP_OUT = G*SENSE - (G-1)*VREF
         *   SENSE    = VEXC * R_ntc / (R9 + R_ntc)
         *
         * Step 1: TEMP_OUT in 0.1 mV from the ADC code.
         * Step 2: SENSE = (TEMP_OUT + (G-1)*VREF) / G.
         * Step 3: R_ntc = R9 * SENSE / (VEXC - SENSE).
         * Step 4: search the monotonic R-T table for the temperature.
         *
         * G is scaled by 1000 (TEMP_NTC_GAIN_MILLI). VEXC and VREF are held in
         * 0.1 mV throughout so a code near the low end keeps its sub-millivolt
         * weight; the intermediate (G-1)*VREF stays well inside int32.
         */
        int32_t tout = ((int32_t)code * (int32_t)VDDA_MV * 10)
                       / (int32_t)ADC_FULL_SCALE_CODES;          /* 0.1 mV */

        int32_t bias = ((int32_t)(TEMP_NTC_GAIN_MILLI - 1000U)
                        * (int32_t)TEMP_NTC_VREF_MV * 10) / 1000; /* 0.1 mV */

        int32_t sense = ((tout + bias) * 1000)
                        / (int32_t)TEMP_NTC_GAIN_MILLI;           /* 0.1 mV */

        int32_t vexc = (int32_t)TEMP_NTC_VEXC_MV * 10;            /* 0.1 mV */

        /* SENSE must sit strictly inside (0, VEXC); outside is short or open. */
        if (sense <= 0 || sense >= vexc) {
            return false;
        }

        /* R_ntc = R9 * SENSE / (VEXC - SENSE), in ohms. */
        int32_t r_ntc = ((int32_t)TEMP_NTC_R9_MOHM * sense)
                        / (vexc - sense);

        /* The table is descending (resistance falls as temperature rises).
         * index 0 = TEMP_NTC_TABLE_LOW_C. */
        {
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
            /* r_ntc below the last entry => hotter than HIGH_C; report the top
             * of the range rather than a fault, so a marginally hot probe reads
             * as TEMP_HIGH (handled by the caller) instead of vanishing. */
            if (r_ntc < (int32_t)TEMP_NTC_R_OHM[n]) {
                *centi_out = (int16_t)(TEMP_NTC_TABLE_HIGH_C * 100);
                return true;
            }
        }
        return false;   /* resistance above the table: colder than a body */
    }

    case TEMP_MODEL_UNCALIBRATED:
    default:
        return false;
    }
}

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
    s_out.calibrated = (TEMP_SENSOR_MODEL != TEMP_MODEL_UNCALIBRATED);
    s_out.probe_fault = false;
    s_out.updates = 0U;
}

void temperature_feed(uint16_t adc_code)
{
    uint16_t avg;
    int16_t  centi = 0;
    bool     converted;

    s_sum += adc_code;
    if (++s_count < TEMP_AVERAGE_WINDOW) {
        return;
    }
    avg = (uint16_t)(s_sum / TEMP_AVERAGE_WINDOW);
    s_sum = 0U;
    s_count = 0U;

    s_out.raw = avg;
    s_out.mv = (uint16_t)ADC_RAW_TO_MV(avg);
    s_out.updates++;

    /* Probe presence. These thresholds are properties of a divider that has not
     * been built, so they are range tests, not a diagnosis, and a fault has to
     * repeat across TEMP_PROBE_FAULT_CONFIRM_WINDOWS averaged windows before it is
     * latched -- one window alone never changes the reported state. */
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
    s_out.calibrated = (TEMP_SENSOR_MODEL != TEMP_MODEL_UNCALIBRATED);

    if (!s_out.calibrated) {
        /* No invented number: the UI shows --.- and the PC sees valid = false. */
        s_out.centi_c = 0;
        s_out.valid = false;
        s_out.state = TEMP_UNCALIBRATED;
        return;
    }

    if (s_out.probe_fault) {
        s_out.centi_c = 0;
        s_out.valid = false;
        s_out.state = TEMP_PROBE_FAULT;
        return;
    }

    if (!converted) {
        s_out.centi_c = 0;
        s_out.valid = false;
        s_out.state = TEMP_PROBE_FAULT;
        return;
    }

    s_out.centi_c = centi;
    s_out.valid = true;
    if (centi < s_low_centi) {
        s_out.state = TEMP_LOW;
    } else if (centi > s_high_centi) {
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
