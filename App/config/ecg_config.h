/**
 * @file    ecg_config.h
 * @brief   Every tunable number the ECG signal chain uses, in one file.
 *
 * Division of responsibility: the filter STRUCTURE (tap counts, shift amounts,
 * and their measured frequency response) is derived and documented by
 * tools/gen_ecg_filters.py in ecg_filter_coeff.h. This file holds the choices
 * that a human might reasonably retune: scales, thresholds and time constants
 * of the detector, plus the geometry of the waveform display.
 *
 * Three independent data paths leave the filter stage, per the Phase 1 brief:
 *
 *   RAW      unfiltered ADC codes, 0..4095. Streamed to the PC and written to
 *            CSV/XLSX. Nothing here may touch it: the course metric is a
 *            0.05-150 Hz recording bandwidth, and truncating the record to a
 *            heart-rate band would destroy the measurement being graded.
 *   DISPLAY  baseline-removed and comb-filtered, for the OLED trace.
 *   QRS      5-22 Hz band, energy-integrated, feeds only the detector.
 *
 * Fixed point throughout. The Cortex-M3 has no FPU, but the real reason is
 * verifiability: the host tests execute the identical integer arithmetic, so a
 * passing synthetic-beat test describes the shipping firmware rather than a
 * floating-point re-imagining of it.
 */
#ifndef ECG_CONFIG_H
#define ECG_CONFIG_H

#include "app_config.h"

/* ------------------------------------------------------------- sample rate */

/** The pipeline hard-depends on this; see ECG_FILTER_DESIGN_FS. */
#define ECG_FS_HZ                   ADC_SAMPLE_RATE_HZ   /* 1000 */

#define ECG_MS_TO_SAMPLES(ms)       ((ms) * ECG_FS_HZ / 1000U)
#define ECG_SAMPLES_TO_MS(n)        ((n) * 1000U / ECG_FS_HZ)

/* ------------------------------------------- RAW -> millivolts at the pin */

#define ECG_RAW_TO_MV(raw)              ADC_RAW_TO_MV(raw)

/* ---------------------------------------------------------------- rail gate */

/**
 * A code pinned near either supply is not a signal. The window is generous
 * because the true bias point of the analog front-end is UNVERIFIED; a mid-rail
 * biased input sits far inside it, and only a genuinely railed input trips it.
 */
#define ECG_RAIL_LOW_CODE           24U
#define ECG_RAIL_HIGH_CODE          (ADC_FULL_SCALE_CODES - 24U)

/* --------------------------------------------------------------- notch band */

typedef enum {
    ECG_NOTCH_50HZ = 0,   /* default: China mains */
    ECG_NOTCH_60HZ = 1,
    ECG_NOTCH_OFF  = 2
} ecg_notch_t;

#define ECG_NOTCH_DEFAULT           ECG_NOTCH_50HZ

/* ----------------------------------------------------- QRS energy pathway */

/**
 * Right shift applied to the squared QRS-band sample. The QRS band-pass output
 * is within int16, so its square is <= 2^31 and >>6 keeps it inside the uint16
 * storage clamp in ecg_signal.c (the clamp is a guard, not a working limit).
 */
#define ECG_SQUARE_SHIFT            6U

/* ------------------------------------------------------------- detection */

/*
 * Adaptive detection (PT-lite), verified by driving the real C over synthetic
 * beats in tests/host/test_ecg_pipeline.c and replayed against captured board
 * data:
 *
 *   SPK     running estimate of the signal (beat) peak energy, Q8 fixed point
 *   NPK     running estimate of the noise-peak energy, Q8 fixed point
 *   thresh  NPK + RATIO% * (SPK - NPK)
 *   fire    energy > thresh and outside the refractory period
 *   search  a quiet stretch longer than SEARCHBACK_RR% of the running mean RR
 *           is bridged by accepting the largest post-refractory candidate if it
 *           exceeds NPK + 25% * (SPK - NPK)
 *
 * Everything is relative to the patient's own amplitude on purpose. The analog
 * front-end gain and bias are UNVERIFIED (see app_config.h), so an absolute
 * count threshold would be tuned to a circuit nobody has built yet. A small
 * real QRS (energy 6..23 on the bench board) is exactly what the old
 * floor-plus-jitter-guard detector could not see; the two-peak estimator needs
 * no absolute minimum.
 */
#define ECG_THRESH_RATIO_PERCENT    50U   /* thresh = NPK + 50% of (SPK - NPK) */

/** Initial NPK as a fraction of the calibration-window maximum (SPK seed). */
#define ECG_NPK_SEED_PERCENT        35U

/** Samples over which an accepted beat's peak is tracked before SPK updates. */
#define ECG_PEAK_TRACK_SAMPLES      100U

/** Divisor of the running-mean updates for SPK / NPK / RR (Q8 fixed point). */
#define ECG_PEAK_TRACK_DIV          8U

/** Noise-peak (NPK) samples closer than this after a beat may be the T wave and
 *  are not allowed to raise the noise estimate. */
#define ECG_NPK_UPDATE_AFTER_SAMPLES 360U

/** Search-back trigger: no beat for this percentage of the running mean RR. */
#define ECG_SEARCHBACK_RR_PERCENT   166U

/** Search-back accept threshold, percentage of (SPK - NPK) above NPK. */
#define ECG_SEARCHBACK_RATIO_PERCENT 25U

/** Lock-out escape: every this many samples without an accepted beat, SPK is
 *  pulled a quarter of the way down toward NPK, never below NPK + FLOOR. */
#define ECG_SPK_DECAY_PERIOD_SAMPLES ECG_MS_TO_SAMPLES(500U)
#define ECG_SPK_FLOOR_ENERGY         3U

/** Samples of filter settling before the detector looks at anything. */
#define ECG_SETTLE_SAMPLES          ECG_MS_TO_SAMPLES(2000U)

/** Samples spent learning the signal's amplitude before any beat is reported. */
#define ECG_CALIBRATE_SAMPLES       ECG_MS_TO_SAMPLES(2000U)

/** Refractory period: no second R within this many samples. 180 ms clears the
 *  300 bpm course ceiling (RR = 200 ms) with margin, while staying above the
 *  ~120 ms the moving-window integrator keeps a single QRS elevated, so one
 *  complex cannot be double-counted. */
#define ECG_REFRACTORY_SAMPLES      ECG_MS_TO_SAMPLES(180U)

/** Peak-to-peak below which the display path is declared to carry no signal. */
#define ECG_FLATLINE_PTP_CODES      25U

/* --------------------------------------------------------- heart-rate logic */

/*
 * Detector timing tolerance, applied to the RR acceptance window so a genuine
 * 30/300 bpm beat is not falsely rejected when its RR is measured one or two
 * samples outside the nominal bound. Measured on the shipping detector: +/-2 ms
 * at 30 bpm and +/-3 ms at 300 bpm with a rate-appropriate stimulus (QT shortens
 * as rate rises). The synthetic test's fixed 240 ms T wave inflates this to
 * +/-12 ms at 300 bpm by overlapping the next complex -- an artifact of the
 * stimulus, not the detector, so the tolerance is sized to the realistic figure.
 *
 * Consequence, stated honestly rather than papered over: this window maps to RR
 * in [192, 2008] ms, so a SUSTAINED interval in the jitter band just outside the
 * nominal range is accepted and published as computed -- 192 ms -> 312 bpm,
 * 2008 ms -> 29 bpm. The published value is the raw 60000/RR with no clamp (see
 * ecg_hr.c publish()); clamping would invent a number the detector did not
 * produce. The acceptance window keeps that jitter band for detection, but
 * ecg_hr.c publish() refuses to emit a rate outside HR_BPM_MIN_VALID..
 * HR_BPM_MAX_VALID (30..300 bpm), so the wire/OLED never carry 29 or 312 bpm;
 * the reading stays blank/ACQUIRING until an interval inside the range arrives.
 */
#define ECG_RR_JITTER_SAMPLES      ECG_MS_TO_SAMPLES(8U)

#define ECG_RR_MIN_SAMPLES          ((uint32_t)(ECG_MS_TO_SAMPLES(60000U / HR_BPM_MAX_VALID) - ECG_RR_JITTER_SAMPLES))
#define ECG_RR_MAX_SAMPLES          ((uint32_t)(ECG_MS_TO_SAMPLES(60000U / HR_BPM_MIN_VALID) + ECG_RR_JITTER_SAMPLES))

/** Beats required before the reading stops being HR_ACQUIRING. */
#define HR_ACQUIRING_MIN_BEATS      3U

/**
 * Odd so the median is a real observation rather than an average of two
 * outliers. One missed or extra beat moves a single element of this window.
 */
#define HR_MEDIAN_WINDOW_ODD        ((HR_MEDIAN_WINDOW | 1U))

/* ------------------------------------------------- display / OLED waveform */

/** Display-only baseline high-pass shift: the OLED trace keeps its own 2-pole
 * leaky baseline tracker with a 2^7-sample time constant (~1.25 Hz per pole)
 * instead of the 0.62 Hz one that also feeds the QRS detector. The faster
 * tracker strips more of the 0.3-1 Hz respiration / electrode-motion drift
 * from the screen (measured 10-cycle baseline drift 79% -> 51% of R on the
 * bench capture) while the detector path is left exactly as validated. */
#define ECG_DISPLAY_BASELINE_SHIFT_K  7U

/** The trace spans the full 128-column width. The time base is selectable on
 * the ECG page (UP zooms in, DOWN zooms out); index 0 is the default 10 s
 * window the course asks the board screen to show:
 *   10 s -> 78 samples/column (128 x 78 = 9984 samples = 9.984 s)
 *    5 s -> 39 (4.992 s), 2 s -> 16 (2.048 s), 1 s -> 8 (1.024 s)
 * Only min/max per column are kept, so a longer window costs no extra RAM:
 * 2 x int16 x 128 columns = 512 bytes for every time base. */
#define WAVE_COLUMNS                128U
#define WAVE_TIME_BASE_COUNT        4U
#define WAVE_TIME_BASE_DEFAULT      0U

/** Trace area inside the 128x64 panel, leaving a header and a footer row. */
#define WAVE_TOP_ROW                14
#define WAVE_BOTTOM_ROW             49
#define WAVE_HEIGHT_ROWS            (WAVE_BOTTOM_ROW - WAVE_TOP_ROW + 1U)

#define WAVE_GAIN_Q4_SHIFT          4U
#define WAVE_MAX_DEVIATION_ROWS     16

#endif /* ECG_CONFIG_H */
