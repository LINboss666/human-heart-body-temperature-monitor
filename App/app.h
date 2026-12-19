/**
 * @file    app.h
 * @brief   Application entry points, so main.c stays the CubeMX template.
 *
 * The whole of main() is:
 *
 *     MX_xxx_Init();
 *     App_Init();
 *     while (1) { App_Loop(); }
 *
 * which keeps the generated file untouched and makes the application reviewable
 * as its own unit.
 */
#ifndef APP_H
#define APP_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Initialise every module and start sampling (the ADC/TIM3/DMA chain runs from
 *  power-up by default; UART batch streaming waits for the PC's START_STREAM).
 *  Long-pressing OK on HOME or the ECG page still stops/restarts sampling. */
void App_Init(void);

/** One iteration of the cooperative super-loop: service, process, render, send. */
void App_Loop(void);

/** Recording state, toggled by KEY_OK on the ECG page or by the PC. */
void App_SetRecording(bool on);
bool App_Recording(void);

/** True while the ADC/TIM3/DMA chain is running (sampling started). */
bool App_Sampling(void);

/**
 * Start sampling on demand: arms the ADC/TIM3/DMA chain, resets the ECG
 * detector/HR/lead/temperature state (keeping the monotonic sample index),
 * turns streaming on and announces PKT_SAMPLE_STATE(running, source).
 * Returns false when calibration or DMA arming failed.
 */
bool App_SamplingStart(uint8_t source);

/** Stop sampling: halts TIM3/ADC/DMA, clears live HR/temperature views, turns
 *  streaming off and announces PKT_SAMPLE_STATE(stopped, source). */
void App_SamplingStop(uint8_t source);

/** Flip sampling, used by the ECG page's long OK press. The key press is local
 *  (SAMPLE_SRC_LOCAL), so the device tells the PC to start/stop its display. */
void App_ToggleSampling(void);

/** Seconds since the current recording started. */
uint32_t App_SessionSeconds(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_H */
