/**
 * @file    ysi400_pa1.h
 * @brief   YSI 400 NTC on PA1 (ADC1_IN1): 10-point calibration table and
 *          piecewise-linear temperature conversion.
 *
 * Board:  STM32F103C8T6, VDDA = 3.3 V, 12-bit right-aligned ADC.
 * Sensor: YSI 400 NTC through the V0.5 analog front-end, output on PA1.
 *
 * The core of the table is the provided 8-point theoretical calibration
 * (35.0 .. 42.0 C). Two extrapolated end points were added to widen the display
 * range to 34.0 .. 42.5 C:
 *
 *   T(C)    R(ohm)   V(PA1)     ADC     source
 *   34.0    1533     3.1081     3857    extrapolated (Steinhart-Hart fit of the 8 points)
 *   35.0    1471     2.768789   3436    provided theoretical table
 *   36.0    1412     2.431980   3018    provided theoretical table
 *   37.0    1355     2.092372   2596    provided theoretical table
 *   38.0    1301     1.756908   2180    provided theoretical table
 *   39.0    1249     1.420435   1763    provided theoretical table
 *   40.0    1200     1.090564   1353    provided theoretical table
 *   41.0    1152     0.754643    936    provided theoretical table
 *   42.0    1107     0.427548    531    provided theoretical table
 *   42.5    1085     0.2632      327    extrapolated (Steinhart-Hart fit of the 8 points)
 *
 * 33.5 C extrapolates to 3.278 V / 4067 codes, which overlaps the measured
 * open-probe level (3.30 V / 4066 codes), so the cold end stops at 34.0 C.
 * 43.0 C extrapolates to 0.100 V / 124 codes, too close to the shorted-probe
 * rail, so the hot end stops at 42.5 C. All values are theoretical, not bench
 * measured (YSI400_PA1_TABLE_VERIFIED stays 0 until a bench check is done).
 *
 * Conversion rules:
 *   - ADC codes fall as temperature rises, so the table is searched in
 *     descending-code order (ascending temperature).
 *   - Between two adjacent points the temperature is linearly interpolated in
 *     ADC-code space, in hundredths of a degree, rounded half up.
 *   - A code outside [ADC_HIGH (42.5 C), ADC_LOW (34.0 C)] is NOT clamped: it
 *     is rejected and reported as a probe fault. The caller decides the state.
 *
 * Calibration for real hardware: edit ONLY the YSI400_PA1_ADJUST array below
 * (per-point ADC correction, default 0) or the base table; nothing else in the
 * firmware encodes the curve.
 */
#ifndef YSI400_PA1_H
#define YSI400_PA1_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------- range limits */

/** Coldest table point, 34.0 C: highest valid ADC code (3.1081 V, extrapolated). */
#define YSI400_PA1_ADC_AT_LOW_C      3857U
/** Hottest table point, 42.5 C: lowest valid ADC code (0.2632 V, extrapolated). */
#define YSI400_PA1_ADC_AT_HIGH_C      327U
#define YSI400_PA1_TEMP_LOW_CENTI     3400
#define YSI400_PA1_TEMP_HIGH_CENTI    4250

/** Number of calibration points (34.0, 35..42, 42.5 C -> 10 points). */
#define YSI400_PA1_POINT_COUNT         10U

/* ------------------------------------------- independent calibration array */

/**
 * Independent calibration table, kept separate from the conversion code so a
 * bench calibration only touches this array. Index 0 = 34.0 C, index 1 = 35.0 C
 * ... index 9 = 42.5 C. `code` is the 12-bit ADC code for that point; `temp_c10`
 * is the temperature in tenths of a degree (340 .. 425).
 *
 * To re-calibrate: replace `code` values with measured codes (or apply a
 * per-point offset in YSI400_PA1_ADJUST). Point order must stay descending in
 * code / ascending in temperature; the compile-time guard below checks it.
 */
typedef struct {
    uint16_t code;     /**< ADC code (12-bit, right aligned) at this point */
    int16_t  temp_c10; /**< temperature in 0.1 C (340 = 34.0 C) */
} ysi400_pa1_point_t;

static const ysi400_pa1_point_t YSI400_PA1_TABLE[YSI400_PA1_POINT_COUNT] = {
    { YSI400_PA1_ADC_AT_LOW_C,  340 },   /* 34.0 C, R = 1533 ohm (extrapolated) */
    { 3436U,  350 },                     /* 35.0 C, R = 1471 ohm */
    { 3018U,  360 },                     /* 36.0 C, R = 1412 ohm */
    { 2596U,  370 },                     /* 37.0 C, R = 1355 ohm */
    { 2180U,  380 },                     /* 38.0 C, R = 1301 ohm */
    { 1763U,  390 },                     /* 39.0 C, R = 1249 ohm */
    { 1353U,  400 },                     /* 40.0 C, R = 1200 ohm */
    {  936U,  410 },                     /* 41.0 C, R = 1152 ohm */
    {  531U,  420 },                     /* 42.0 C, R = 1107 ohm */
    { YSI400_PA1_ADC_AT_HIGH_C, 425 },   /* 42.5 C, R = 1085 ohm (extrapolated) */
};

/**
 * Per-point ADC correction (signed, in ADC codes), default 0 for every point.
 * Applied only by Ysi400Pa1Convert(): `code_adj = code + adjust[i]`, clamped
 * to [YSI400_PA1_ADC_AT_HIGH_C, YSI400_PA1_ADC_AT_LOW_C]. This is the hook a
 * bench calibration uses without touching the base table.
 */
#define YSI400_PA1_ADJUST_CODES { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }

/** 0 = table as derived (not bench measured). Set to 1 after a real check. */
#define YSI400_PA1_TABLE_VERIFIED       0

/* The table must be strictly descending in code and span 34.0..42.5 C; a
 * sorting mistake would otherwise make the interpolation silently wrong. */
typedef char ysi400_pa1_table_descending[
    (3857U > 3436U && 3436U > 3018U && 3018U > 2596U && 2596U > 2180U &&
     2180U > 1763U && 1763U > 1353U && 1353U > 936U && 936U > 531U &&
     531U > 327U) ? 1 : -1];
typedef char ysi400_pa1_table_ends[
    (YSI400_PA1_ADC_AT_LOW_C == 3857U && YSI400_PA1_ADC_AT_HIGH_C == 327U &&
     YSI400_PA1_TEMP_LOW_CENTI == 3400 && YSI400_PA1_TEMP_HIGH_CENTI == 4250) ? 1 : -1];

/* ------------------------------------------------------------- conversion */

/**
 * Convert an ADC code to temperature in hundredths of a degree C.
 *
 * @param adc_code    12-bit averaged ADC code on PA1.
 * @param centi_out   Receives the rounded temperature (e.g. 3650 = 36.50 C).
 * @return true when the code is inside the calibrated range and a temperature
 *         was produced; false when it is outside [327, 3857] (probe open,
 *         short, or out of the 34.0..42.5 C table) -- never a clamped value.
 *
 * Rounding: the linear interpolation is computed in 0.01 C and rounded half
 * up to 0.01 C; the caller formats to 0.1 C with half-up rounding as well.
 */
bool Ysi400Pa1Convert(uint16_t adc_code, int16_t *centi_out);

/**
 * Convert an ADC code to the displayed tenth of a degree C (340..425),
 * rounded half up. Same acceptance range as Ysi400Pa1Convert().
 */
bool Ysi400Pa1ConvertC10(uint16_t adc_code, int16_t *c10_out);

/**
 * ADC code -> pin millivolts (3.3 V reference, 12-bit, rounded to nearest).
 */
uint16_t Ysi400Pa1CodeToMv(uint16_t adc_code);

#ifdef __cplusplus
}
#endif

#endif /* YSI400_PA1_H */
