/**
 * @file    app_config.h
 * @brief   Single place for every tunable number in the application layer.
 *
 * Phase 1 rule this file exists to enforce: no magic numbers outside here.
 * Anything whose true value depends on analog hardware that has not been built
 * yet is marked UNVERIFIED and is safe to change without touching logic.
 */
#ifndef APP_CONFIG_H
#define APP_CONFIG_H

/* ----------------------------------------------------------------─ identity */

#define FW_VERSION_MAJOR              1U
#define FW_VERSION_MINOR              1U
#define FW_VERSION_PATCH              0U
#define FW_VERSION_STRING             "1.1.0-ad8232-v05"
/*
 * 3: the AD8232 V0.5 board adaptation. Heart rate is now u16 on the wire in
 * ECG_BATCH and STATUS, and SET_CONFIG's HR alarm band is u16, because the
 * course range 30..300 bpm cannot fit a single byte (300 would truncate to 44).
 * A V2 frame is one byte narrower in its HR field, so this is a format change
 * and the version is bumped rather than silently widening a field. The PC tool
 * in this repository is updated in lockstep; a V2 parser cannot read a V3 frame
 * and vice versa.
 */
#define PROTOCOL_VERSION              0x03U

/* ------------------------------------------------------------- clock domain */
/* Informational only; the real values live in the generated SystemClock_Config.
 * Referenced by comments and by the sample-rate derivation below.            */
#define TIMER_CLOCK_TIM3_HZ             72000000UL
#define TIM3_PRESCALER                  71U
#define TIM3_AUTO_RELOAD                999U

/** TIM3 update rate = 72e6 / (71+1) / (999+1) = 1000 Hz. Must match .ioc. */
#define ADC_SAMPLE_RATE_HZ              1000U

/** Microseconds between two consecutive frames of the same channel. */
#define ADC_SAMPLE_PERIOD_US            (1000000UL / ADC_SAMPLE_RATE_HZ)

/* --------------------------------------------------------- ADC electricals */

/** Full-scale ADC code count for a 12-bit result. */
#define ADC_FULL_SCALE_CODES            4095U
#define ADC_BITS                        12U

/** Supply at the ADC reference pin, millivolts. Measure before trusting mV. */
#define VDDA_MV                         3300U

/**
 * Shared primitive: a 12-bit code to millivolts at the ADC pin. Both the ECG
 * and temperature paths need it, and neither should own the other's config.
 * This is the pin, not the body-surface potential - see the front-end
 * constants below for why those are not the same thing.
 */
#define ADC_RAW_TO_MV(raw)              ((int32_t)((int32_t)(raw) * VDDA_MV / ADC_FULL_SCALE_CODES))

/*
 * ECG analog front-end transfer function, as far as the MCU knows it:
 *
 *     V_PA0 = (V_heart * ECG_FRONTEND_GAIN) + ECG_FRONTEND_OFFSET_MV
 *
 * Front-end parameters supplied by the hardware design (2026-12-18): voltage
 * gain 156, output offset 1.65 V (mid-rail), VDDA 3.30 V. The firmware still
 * reports raw codes / pin millivolts; the host applies this transfer function
 * for the "estimated body-surface mV" export columns. These are nominal design
 * values, not a bench calibration with a signal generator.
 */
#define ECG_FRONTEND_GAIN               156.0f
#define ECG_FRONTEND_OFFSET_MV          1650.0f
#define ECG_FRONTEND_PARAMS_VERIFIED    1       /* hardware-supplied parameters */

/* --------------------------------------------------- ADC / DMA acquisition */

/**
 * One "frame" is one TIM3 trigger, which converts both ranks: ECG then TEMP.
 * A block is therefore ACQ_FRAMES_PER_BLOCK * 2 half-words, and the length is
 * even by construction - which is what keeps the ECG/temperature interleave
 * aligned across the circular wrap. An odd buffer length would silently swap
 * the two channels at every wrap.
 */
#define ACQ_FRAMES_PER_BLOCK        128U
#define ACQ_BLOCK_COUNT             2U

/** Total DMA ring: 2 blocks, 2 channels per frame, 2 bytes per sample = 1024 B. */
#define ADC_DMA_FRAME_COUNT         (ACQ_FRAMES_PER_BLOCK * ACQ_BLOCK_COUNT)
#define ADC_DMA_WORD_COUNT          (ADC_DMA_FRAME_COUNT * 2U)

/** One millisecond per frame at 1 kHz, so a block is 128 ms of signal. */
#define ACQ_BLOCK_PERIOD_MS         ACQ_FRAMES_PER_BLOCK

/* --------------------------------------------------------------- heartbeat */

/** Normal-range hints for the OK / LOW / HIGH status text. */
#define HR_BPM_LOW_DEFAULT              60U
#define HR_BPM_HIGH_DEFAULT             100U

/** Buzzer alarm thresholds for heart rate: sound only for a DISPLAYED valid
 *  rate below 60 or above 100 bpm. No valid rate (-- / ACQUIRING / lead-off)
 *  never sounds the buzzer. */
#define HR_ALARM_LOW_BPM                60U
#define HR_ALARM_HIGH_BPM               100U

/** Physiological acceptance window; detections outside this RR are rejected.
 *  Course monitoring range 30..300 bpm: the top of the window is what forces
 *  heart rate to be a u16 everywhere, since 300 does not fit a byte. */
#define HR_BPM_MIN_VALID                30U
#define HR_BPM_MAX_VALID                300U

/** Number of most recent valid RR intervals used for the displayed value. */
#define HR_MEDIAN_WINDOW                5U

/* ------------------------------------------------------------ lead detect */

/**
 * Hardware fly-wiring verification flag. The AD8232 V0.5 PCB routes LO+/LO- to
 * the wrong pins (PC13/PC14); the corrected connections are LOP -> PB0 and
 * LON -> PB1. Until the user has physically broken the wrong traces, flown the
 * wires and checked them, this stays 0 and the lead state machine reports
 * UNKNOWN with HR forced invalid -- even though the firmware reads PB0/PB1 and
 * keeps streaming RAW for bench debugging.
 *
 * This is a wiring fact, deliberately NOT the same flag as
 * ECG_FRONTEND_PARAMS_VERIFIED (analog gain/bias), temperature calibration, or
 * RTC validity. No boot-time self-certification is permitted: the user flips
 * this manually only after the wiring is confirmed.
 */
#define ECG_LEAD_INPUTS_VERIFIED        1

/** Lead-off (LO high) confirm time: bounded debounce before DISCONNECTED. */
#define LEAD_OFF_CONFIRM_MS             30U
/** Both-low stabilisation wait before a lead pair may be called CONNECTED. */
#define LEAD_RECONNECT_STABLE_MS        300U

/* ------------------------------------------------------------- temperature */

/* The update period is not defined here on purpose. It used to be a hand-written
 * 250U sitting next to TEMP_AVERAGE_WINDOW's own 250U in
 * temperature_calibration.h, two literals that had to agree with each other and
 * with the sample rate but nothing checked. It is now derived there. */

/** Display resolution is 0.1 degC; internal unit is centi-degC (3657 = 36.57). */
#define TEMP_DISPLAY_DECIMALS           1U

/* -------------------------------------------------------------------- UART */

#define UART_BAUD_RATE                  230400UL

/** RX ring buffer size in bytes. Must be a power of two. */
#define UART_RX_RING_SIZE               256U

/** Largest single frame we will ever build or accept: header + max payload + CRC. */
#define PROTOCOL_MAX_PAYLOAD            64U
#define PROTOCOL_HEADER_SIZE            12U
#define PROTOCOL_CRC_SIZE               2U
#define PROTOCOL_MAX_FRAME              (PROTOCOL_HEADER_SIZE + PROTOCOL_MAX_PAYLOAD + PROTOCOL_CRC_SIZE)

/** Blocking TX timeout. A 70-byte frame takes ~3 ms at 230400 8N1. */
#define UART_TX_TIMEOUT_MS              50U

/* -------------------------------------------------------------- scheduler */

/** Main-loop period target, milliseconds. Also the UI tick granularity. */
#define APP_TICK_PERIOD_MS              5U

/** OLED frame interval, milliseconds. 20 ms -> 50 Hz ceiling, see kk_ui_config.h. */
#define UI_FRAME_INTERVAL_MS            40U   /* 25 FPS */

/** STATUS packet period, milliseconds. */
#define DIAG_STATUS_PERIOD_MS           500U

/** TEMP_STATUS packet period, milliseconds. */
#define TEMP_STATUS_PERIOD_MS           500U

/* ------------------------------------------------------------------ alarm */

/* Audible alarm buzzer on PA8 (TIM1_CH1). The course brief asks for an alarm
 * on abnormal body temperature (basic) and abnormal heart rate (advanced).
 * Pattern: BUZZER_ALARM_ON_MS sounding, then silent until the period elapses,
 * repeating while the alarm condition holds. */
#define BUZZER_ALARM_ON_MS              200U
#define BUZZER_ALARM_PERIOD_MS          1000U

/* Long-press OK on the ECG monitor page toggles sampling. KK_UI reports only
 * key presses, so the hold duration is measured here against the debounced
 * button state. */
#define UI_OK_LONG_PRESS_MS             700U

#endif /* APP_CONFIG_H */
