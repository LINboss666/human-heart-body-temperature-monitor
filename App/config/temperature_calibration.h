/**
 * @file    temperature_calibration.h
 * @brief   Temperature transfer function, isolated so that only this file
 *          changes when the analog front-end is finally built.
 *
 * STATUS: NTC_YSI400, calibrated from the schematic netlist. The temperature
 * front-end is a YSI 400-series NTC probe (R25 = 2252 ohm) driven by the
 * on-board analog front-end, whose component values were read from
 * Netlist_Schematic2 (see the transfer-function derivation below).
 *
 * The contract that stays fixed regardless of the eventual sensor is:
 *   temperature_raw    -> always available (ADC code, and code as pin mV)
 *   temperature_centi_c -> only valid when state == TEMP_OK
 *
 * When calibration is not filled in, state stays TEMP_UNCALIBRATED and the UI
 * must print "--.-" rather than a plausible-looking number.
 */
#ifndef TEMPERATURE_CALIBRATION_H
#define TEMPERATURE_CALIBRATION_H

#include "app_config.h"

/* ------------------------------------------------------------- model switch */

typedef enum {
    TEMP_MODEL_UNCALIBRATED = 0, /**< default; produces TEMP_UNCALIBRATED */
    TEMP_MODEL_LINEAR_MV,        /**< centi = (pin_mV - intercept) * 100 / slope */
    TEMP_MODEL_NTC_YSI400        /**< YSI 400 NTC via the analog front-end */
} temp_sensor_model_t;

/* Preprocessor-visible numeric ids. The enum values above are not usable in
 * #if (the preprocessor runs before enums exist), so a model-dependent branch
 * compares against these #defines instead. */
#define TEMP_MODEL_ID_UNCALIBRATED   0
#define TEMP_MODEL_ID_LINEAR_MV      1
#define TEMP_MODEL_ID_NTC_YSI400     2

/**
 * Which model temperature.c will run.
 *
 * It is #ifndef-guarded for one reason: tests/host/test_temperature.c overrides
 * it so the linear and table branches are actually compiled and executed rather
 * than left as untested dead code. The firmware build does not define it, so
 * this header's value is the shipping default.
 */
#ifndef TEMP_SENSOR_MODEL
#define TEMP_SENSOR_MODEL           TEMP_MODEL_NTC_YSI400
#endif

/* ----------------------------------------------------- NTC front-end model */
/* The YSI 400 probe is driven by an on-board analog front-end (OPA2333 based).
 * Component values below are read from the schematic netlist, not measured.
 * Derivation (see Netlist_Schematic2):
 *
 *   VEXC = 3V3 * R8/(R6+R7+R8)
 *        = 3.3 * 10k/(75k+15k+10k) = 0.3300 V
 *   VREF = 3V3 * R13/(R10+R11+R12+R13)
 *        = 3.3 * 10k/(200k+10k+1.5k+10k) = 0.1490 V
 *   SENSE = VEXC * R_ntc / (R9 + R_ntc)          (R9 in series, NTC to GND)
 *   TEMP_OUT = G * SENSE - (G-1) * VREF
 *     where G = 1 + (R4||R5)/R3 = 1 + (75k||24k)/1k = 19.182
 *
 *   At 45 C, R_ntc = 1070 ohm, SENSE = 0.1490 V = VREF, so TEMP_OUT = VREF.
 *   The design maps the top of the body range down to VREF on purpose, leaving
 *   the full ADC range above it unused and a healthy margin below.
 */
#define TEMP_NTC_VEXC_MV            330U     /* 0.3300 V excitation */
#define TEMP_NTC_VREF_MV            149U     /* 0.1490 V bias */
#define TEMP_NTC_R9_MOHM            1300U    /* series resistor, ohms (1.3k) */
#define TEMP_NTC_GAIN_MILLI         19182U   /* G * 1000 = 19.182 */

/* The YSI 400 R-T curve over the physiological band, one entry per degree C.
 * Resistance in ohms; source is the public YSI 400 series table (R25 = 2252).
 * Only the body-temperature band matters: the detector rejects anything the
 * lookup cannot place, so entries outside it are unnecessary. */
#define TEMP_NTC_TABLE_LOW_C        25
#define TEMP_NTC_TABLE_HIGH_C       45

/* ---------------------------------------------------- plausible body range */

/** Acceptance window for a computed body temperature, centi-degC. */
#define TEMP_CENTI_MIN_VALID        2500   /* 25.00 C */
#define TEMP_CENTI_MAX_VALID        4500   /* 45.00 C */

/** Alarm bands, editable at runtime via the settings page / protocol. */
#define TEMP_CENTI_LOW_DEFAULT      3500   /* 35.00 C */
#define TEMP_CENTI_HIGH_DEFAULT     3750   /* 37.50 C */

/* --------------------------------------------- raw code sanity / probe fault */

/**
 * Probe-open and probe-short thresholds, in averaged ADC codes.
 *
 * The thresholds are model-specific because "near the rails is not a real
 * temperature" means different things for a placeholder divider and for the
 * YSI 400 front-end.
 *
 * NTC front-end (TEMP_MODEL_NTC_YSI400): a healthy probe drives TEMP_OUT
 * between ~185 codes (45 C) and ~1619 codes (25 C). A detached probe floats
 * SENSE high past the 25 C end, and a shorted probe sends SENSE to 0, pushing
 * TEMP_OUT below VREF (~185 codes). The thresholds bracket that band with
 * margin. Derived from the transfer function, not measured; tighten after a
 * bench check.
 */
#if TEMP_SENSOR_MODEL == TEMP_MODEL_ID_NTC_YSI400
#define TEMP_ADC_OPEN_THRESHOLD     1750U   /* above 25 C end; derived */
#define TEMP_ADC_SHORT_THRESHOLD    120U    /* below 45 C end; derived */
#else
#define TEMP_ADC_OPEN_THRESHOLD     (ADC_FULL_SCALE_CODES - 64U)  /* placeholder */
#define TEMP_ADC_SHORT_THRESHOLD    64U                           /* placeholder */
#endif

/*
 * Probe confirmation is counted in AVERAGED WINDOWS, which is the unit the
 * streaks in temperature.c actually advance in: they are only touched once a
 * TEMP_AVERAGE_WINDOW average completes, so one step is TEMP_UPDATE_PERIOD_MS
 * long and not 1 ms. Naming them WINDOWS_ keeps the unit in the identifier.
 *
 * 2 fault windows and 4 healthy windows give ~500 ms to report a detached probe
 * and ~1 s to clear one at the shipping 1 kHz / 250-sample decimation: slow enough
 * that no single window decides anything, fast enough to demonstrate at a bench.
 * Recovery is the more conservative of the two on purpose, so a marginally
 * contacting probe cannot flicker the alarm.
 */
#define TEMP_PROBE_FAULT_CONFIRM_WINDOWS  2U
#define TEMP_PROBE_OK_CONFIRM_WINDOWS     4U

/** Derived wall-clock cost of each; asserted against 500/1000 in the host test. */
#define TEMP_PROBE_FAULT_CONFIRM_MS \
    ((uint32_t)TEMP_PROBE_FAULT_CONFIRM_WINDOWS * TEMP_UPDATE_PERIOD_MS)
#define TEMP_PROBE_OK_CONFIRM_MS \
    ((uint32_t)TEMP_PROBE_OK_CONFIRM_WINDOWS * TEMP_UPDATE_PERIOD_MS)

/* --------------------------------------------------------- model parameters */

/**
 * TEMP_MODEL_LINEAR_MV: a sensor whose output is a straight line in pin mV,
 *   centi = (pin_mV - TEMP_LINEAR_INTERCEPT_MV) * 100000 / slope_nv_per_centi
 *
 * Both numbers are UNVERIFIED and describe no real part. They are chosen so the
 * branch is exercisable at all: with these values an ADC code near mid-scale
 * lands inside TEMP_CENTI_MIN..MAX_VALID, which lets tests/host/
 * test_temperature_calibrated.c actually reach a successful conversion instead
 * of only ever exercising the rejection path. A placeholder of
 * "1 mV per 0.01 C" would have mapped mid-scale to 11 C, silently turning every
 * calibrated test into a rejection test.
 */
#define TEMP_LINEAR_SLOPE_NV_PER_CENTI   30000L  /* UNVERIFIED placeholder */
#define TEMP_LINEAR_INTERCEPT_MV             500L  /* UNVERIFIED placeholder */

/**
 * TEMP_MODEL_NTC_YSI400: the YSI 400 NTC resistance table over the body band.
 * Index 0 is TEMP_NTC_TABLE_LOW_C (25 C); each entry is the probe resistance in
 * ohms at that whole-degree temperature. Source: public YSI 400 series table.
 */
static const uint16_t TEMP_NTC_R_OHM[] = {
    2252U, 2168U, 2087U, 2009U, 1933U, 1860U, 1790U, 1723U,
    1658U, 1598U, 1540U, 1486U, 1433U, 1381U, 1330U, 1280U,
    1232U, 1186U, 1144U, 1105U, 1070U
};

/* ------------------------------------------------------------- smoothing */

/**
 * Decimation of the 1 kHz channel into the application-level reading. The ADC
 * keeps sampling at 1 kHz for the ECG path; temperature is averaged over this
 * many samples, which is also the fault-confirm time base.
 */
#define TEMP_AVERAGE_WINDOW         250U   /* 250 ms, comfortably <= 500 ms */

/**
 * Wall-clock length of one averaged update, and therefore of one step of the
 * probe-confirmation streaks above. Derived rather than restated so the two
 * cannot drift apart: TEMP_AVERAGE_WINDOW or the sample rate changes, and this
 * follows. temperature.c asserts at compile time that it divides exactly.
 *
 * The course requirement is an application-level temperature reading at least
 * every 500 ms; 250 ms leaves a 2x margin.
 */
#define TEMP_UPDATE_PERIOD_MS \
    ((uint32_t)TEMP_AVERAGE_WINDOW * 1000U / (uint32_t)ADC_SAMPLE_RATE_HZ)

/** Integer rounded division helper shared with temperature.c. */
#define TEMP_DIV_ROUND(nom, den)    (((nom) + ((den) / 2)) / (den))

#endif /* TEMPERATURE_CALIBRATION_H */
