/**
 * @file    temperature_calibration.h
 * @brief   Temperature model switch, probe-fault thresholds and sampling
 *          cadence. The actual calibration curve lives in its own array so a
 *          bench calibration only touches that array.
 *
 * Default model: TEMP_MODEL_ID_NTC_YSI400_PA1, the YSI 400 NTC on PA1 with the
 * 10-point calibration table in App/temperature/ysi400_pa1.h (34.0 .. 42.5 C:/n * the given 8 theoretical points 35..42 C plus extrapolated 34.0 and 42.5 C
 * ends; 0.1 C resolution, piecewise-linear interpolation, codes fall as
 * temperature rises). The older netlist-derived 25..45 C model stays
 * compiled as TEMP_MODEL_ID_NTC_YSI400 for reference but is no longer the
 * shipping default.
 *
 * The contract that stays fixed regardless of the sensor is:
 *   temperature_raw    -> always available (ADC code, and code as pin mV)
 *   temperature_centi_c -> only valid when valid == true
 *
 * When calibration is not filled in, state stays TEMP_UNCALIBRATED and the UI
 * must print "--.-" rather than a plausible-looking number.
 */
#ifndef TEMPERATURE_CALIBRATION_H
#define TEMPERATURE_CALIBRATION_H

#include "app_config.h"

/* ------------------------------------------------------------- model switch */

typedef enum {
    TEMP_MODEL_UNCALIBRATED = 0, /**< produces TEMP_UNCALIBRATED */
    TEMP_MODEL_LINEAR_MV,        /**< centi = (pin_mV - intercept) * 100 / slope */
    TEMP_MODEL_NTC_YSI400,       /**< legacy netlist model, 25..45 C */
    TEMP_MODEL_NTC_YSI400_PA1    /**< YSI 400 on PA1, 10-point 34..42.5 C table */
} temp_sensor_model_t;

/* Preprocessor-visible numeric ids. The enum values above are not usable in
 * #if (the preprocessor runs before enums exist), so a model-dependent branch
 * compares against these #defines instead. */
#define TEMP_MODEL_ID_UNCALIBRATED    0
#define TEMP_MODEL_ID_LINEAR_MV       1
#define TEMP_MODEL_ID_NTC_YSI400      2
#define TEMP_MODEL_ID_NTC_YSI400_PA1  3

/**
 * Which model temperature.c will run.
 *
 * It is #ifndef-guarded because tests/host/test_temperature*.c override it so
 * the linear/table/uncalibrated branches are actually compiled and executed
 * rather than left as untested dead code. The firmware build does not define
 * it, so this header's value is the shipping default.
 *
 * The value MUST be a preprocessor-visible numeric id (TEMP_MODEL_ID_*), never
 * one of the enum constants above: an enum name is not a macro, so inside #if
 * it would expand to 0 and silently select the wrong threshold branch.
 */
#ifndef TEMP_SENSOR_MODEL
#define TEMP_SENSOR_MODEL                TEMP_MODEL_ID_NTC_YSI400_PA1
#define TEMP_SENSOR_MODEL_DEFAULTED      1
#endif

/* ---------------------------------------------------- YSI 400 PA1 table */

/* ---------------------------------------------------- sensor acceptance band */

/** Acceptance window for a computed body temperature, centi-degC. */
#define TEMP_CENTI_MIN_VALID        2500   /* 25.00 C */
#define TEMP_CENTI_MAX_VALID        4500   /* 45.00 C */

/** Alarm bands, editable at runtime via the settings page / protocol. */
#define TEMP_CENTI_LOW_DEFAULT      3500   /* 35.00 C */
#define TEMP_CENTI_HIGH_DEFAULT     3730   /* 37.30 C: axillary fever line */

/* --------------------------------------------- raw code sanity / probe fault */

/**
 * Probe-open and probe-short thresholds, in averaged ADC codes.
 *
 * For the PA1 YSI 400 table the healthy range is 327 (42.5 C) .. 3857 (34.0 C)
 * codes, i.e. 0.263 V .. 3.108 V. A detached probe drives PA1 to ~3.3 V
 * (measured: 3.30 V with the probe unplugged, 0 V with it shorted); the
 * extrapolated 33.5 C point is 3.278 V / 4067 codes, which would collide with
 * that open-probe level, so the cold end stops at 34.0 C. The short threshold
 * sits below 42.5 C (43.0 C would be 124 codes, too close to the 0 V rail).
 * These are range heuristics; CAP_PROBE_HW_DETECT stays clear. The PA1 pair is
 * guarded at compile time below.
 */
#if TEMP_SENSOR_MODEL == TEMP_MODEL_ID_NTC_YSI400_PA1
#define TEMP_ADC_OPEN_THRESHOLD     3950U  /* above 34.0 C end (3857); 33.5 C=4067 */
#define TEMP_ADC_SHORT_THRESHOLD     200U  /* below 42.5 C end (327); 43.0 C=124 */
/* The shipping pair is 3950 / 200; any PA1 build must keep it. */
typedef char temp_ntc_thresholds_must_be_3950_and_200[
    (TEMP_ADC_OPEN_THRESHOLD == 3950U && TEMP_ADC_SHORT_THRESHOLD == 200U) ? 1 : -1];
#elif TEMP_SENSOR_MODEL == TEMP_MODEL_ID_NTC_YSI400
/* Legacy netlist model keeps its derived 1750 / 120 pair. */
#define TEMP_ADC_OPEN_THRESHOLD     1750U  /* above 25 C end; derived */
#define TEMP_ADC_SHORT_THRESHOLD    120U   /* below 45 C end; derived */
typedef char temp_ntc_thresholds_must_be_1750_and_120[
    (TEMP_ADC_OPEN_THRESHOLD == 1750U && TEMP_ADC_SHORT_THRESHOLD == 120U) ? 1 : -1];
#else
#define TEMP_ADC_OPEN_THRESHOLD     (ADC_FULL_SCALE_CODES - 64U)  /* placeholder */
#define TEMP_ADC_SHORT_THRESHOLD    64U                           /* placeholder */
#endif

/*
 * Compile-time guard for the default production configuration. The firmware
 * build does not define TEMP_SENSOR_MODEL, so TEMP_SENSOR_MODEL_DEFAULTED is
 * defined and these assertions run there: the default must resolve to the PA1
 * model id and the thresholds must be the actual 3950 / 200 pair.
 */
#if defined(TEMP_SENSOR_MODEL_DEFAULTED)
typedef char temp_default_model_must_be_ysi400_pa1[
    (TEMP_SENSOR_MODEL == TEMP_MODEL_ID_NTC_YSI400_PA1) ? 1 : -1];
typedef char temp_default_thresholds_must_be_3950_and_200[
    (TEMP_ADC_OPEN_THRESHOLD == 3950U && TEMP_ADC_SHORT_THRESHOLD == 200U) ? 1 : -1];
#endif

/*
 * Probe confirmation is counted in AVERAGED WINDOWS, which is the unit the
 * streaks in temperature.c advance in: they are only touched once a
 * TEMP_AVERAGE_WINDOW average completes, so one step is TEMP_UPDATE_PERIOD_MS
 * long. 2 fault windows and 4 healthy windows give ~200 ms to report a
 * detached probe and ~400 ms to clear one at 1 kHz / 100-sample decimation.
 */
#define TEMP_PROBE_FAULT_CONFIRM_WINDOWS  2U
#define TEMP_PROBE_OK_CONFIRM_WINDOWS     4U

/** Derived wall-clock cost of each; asserted against the test values below. */
#define TEMP_PROBE_FAULT_CONFIRM_MS \
    ((uint32_t)TEMP_PROBE_FAULT_CONFIRM_WINDOWS * TEMP_UPDATE_PERIOD_MS)
#define TEMP_PROBE_OK_CONFIRM_MS \
    ((uint32_t)TEMP_PROBE_OK_CONFIRM_WINDOWS * TEMP_UPDATE_PERIOD_MS)

/* ------------------------------------------------ legacy model parameters */

/**
 * TEMP_MODEL_LINEAR_MV: a sensor whose output is a straight line in pin mV,
 *   centi = (pin_mV - TEMP_LINEAR_INTERCEPT_MV) * 100000 / slope_nv_per_centi
 *
 * Both numbers are UNVERIFIED and describe no real part; they exist so the
 * linear branch is exercisable in tests.
 */
#define TEMP_LINEAR_SLOPE_NV_PER_CENTI   30000L  /* UNVERIFIED placeholder */
#define TEMP_LINEAR_INTERCEPT_MV             500L  /* UNVERIFIED placeholder */

/**
 * TEMP_MODEL_NTC_YSI400 (legacy): the YSI 400 NTC resistance table over the
 * 25..45 C band, used by the old netlist-derived transfer function in
 * temperature.c. Not the shipping model any more.
 */
#define TEMP_NTC_VEXC_MV            330U     /* 0.3300 V excitation */
#define TEMP_NTC_VREF_MV            149U     /* 0.1490 V bias */
#define TEMP_NTC_R9_MOHM            1300U    /* series resistor, ohms (1.3k) */
#define TEMP_NTC_GAIN_MILLI         19182U   /* G * 1000 = 19.182 */
#define TEMP_NTC_TABLE_LOW_C        25
#define TEMP_NTC_TABLE_HIGH_C       45
static const uint16_t TEMP_NTC_R_OHM[] = {
    2252U, 2168U, 2087U, 2009U, 1933U, 1860U, 1790U, 1723U,
    1658U, 1598U, 1540U, 1486U, 1433U, 1381U, 1330U, 1280U,
    1232U, 1186U, 1144U, 1105U, 1070U
};

/* ------------------------------------------------------------- smoothing */

/**
 * Decimation of the 1 kHz channel into the application-level reading: one
 * temperature update every 100 ms (100 samples), so the 10 Hz temperature view
 * runs without blocking the 1 kHz ECG path. This window is also the
 * fault-confirm time base.
 */
#define TEMP_AVERAGE_WINDOW         100U   /* 100 ms -> 10 updates per second */

/**
 * Wall-clock length of one averaged update, and therefore of one step of the
 * probe-confirmation streaks. Derived rather than restated so the two cannot
 * drift apart: TEMP_AVERAGE_WINDOW or the sample rate changes, and this
 * follows. temperature.c asserts at compile time that it divides exactly.
 */
#define TEMP_UPDATE_PERIOD_MS \
    ((uint32_t)TEMP_AVERAGE_WINDOW * 1000U / (uint32_t)ADC_SAMPLE_RATE_HZ)

/** Moving-average window for the displayed temperature, in 100 ms updates.
 * 10 x 100 ms = 1.0 s: the course test requires the settled reading to jump
 * by no more than 0.2 C, and a 1 s boxcar cuts the ADC/quantisation ripple by
 * more than the 0.5 s one while still reflecting a probe move within 1 s. */
#define TEMP_MOVING_AVERAGE_POINTS   10U   /* 10 x 100 ms = 1.0 s */

/** Display dead-band in 0.01 C: the shown value only follows the moving
 * average once it is at least this far away (0.08 C, below the 0.1 C display
 * resolution). Stops the last digit flickering between two adjacent tenths
 * without hiding a real temperature change. */
#define TEMP_DISPLAY_HYSTERESIS_CENTI 8

/** Integer rounded division helper shared with temperature.c. */
#define TEMP_DIV_ROUND(nom, den)    (((nom) + ((den) / 2)) / (den))

#endif /* TEMPERATURE_CALIBRATION_H */
