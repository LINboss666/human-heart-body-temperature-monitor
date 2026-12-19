/**
 * @file    temperature.h
 * @brief   Temperature channel service, split into raw and calibrated layers.
 *
 * The split is the whole point. The temperature front-end is another project
 * member's design and is not in this repository, so the calibration is not
 * merely unconfigured, it is unknown. Rather than invent a curve and print a
 * plausible 36.5, the calibrated layer reports TEMP_UNCALIBRATED and leaves the
 * raw code and its millivolts available - which is exactly what makes the
 * calibration possible later, since it needs the raw numbers.
 *
 * When the real sensor is characterised, only temperature_calibration.h and the
 * single function TemperatureConvert() change. Nothing downstream does.
 */
#ifndef TEMPERATURE_H
#define TEMPERATURE_H

#include <stdbool.h>
#include <stdint.h>

#include "temperature_calibration.h"
#include "protocol/protocol.h"   /* temp_state_t */

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t      raw;           /**< averaged 12-bit ADC code, always available */
    uint16_t      filtered_raw;  /**< same averaged (moving-average) code */
    uint16_t      mv;            /**< millivolts at the ADC pin */
    int16_t       centi_c;       /**< hundredths of a degree, moving-averaged */
    int16_t       c10;           /**< displayed tenths of a degree (half-up) */
    temp_state_t  state;
    bool          valid;         /**< centi_c may be shown */
    bool          calibrated;    /**< false while the model is TEMP_MODEL_UNCALIBRATED */
    bool          probe_fault;
    bool          debug_enabled; /**< runtime debug output (TEMP_STATUS debug packet) */
    uint32_t      updates;       /**< completed 100 ms decimation windows */
} temperature_t;

/** Reset accumulators and state. */
void temperature_init(void);

/**
 * Feed one temperature ADC code. Call once per acquisition frame; the module
 * decimates internally so the 1 kHz sample rate is preserved for the ECG path
 * while the application-level reading updates on its own slower cadence.
 */
void temperature_feed(uint16_t adc_code);

/** Snapshot of the current reading. Never blocks. */
void temperature_get(temperature_t *out);

/** Debug helpers: last un-averaged code, last 100 ms filtered code. */
uint16_t temperature_raw_code(void);
uint16_t temperature_filtered_code(void);

/**
 * Convert a code through the active model without touching the moving
 * average, for the debug packet / host tests. Returns false when the code is
 * not convertible (out of range or uncalibrated model).
 */
bool temperature_convert_debug(uint16_t adc_code, int16_t *centi_out, uint16_t *c10_out);

/** Enable/disable the periodic debug output (TEMP_STATUS debug packet). */
void temperature_debug_set(bool enabled);
bool temperature_debug_enabled(void);

/** Runtime-editable alarm bands, in hundredths of a degree. */
void temperature_set_alarm_bands(int16_t low_centi, int16_t high_centi);
void temperature_get_alarm_bands(int16_t *low_centi, int16_t *high_centi);

#ifdef __cplusplus
}
#endif

#endif /* TEMPERATURE_H */
