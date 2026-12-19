/*
 * Synthetic-beat tests for the ECG conditioning chain and the heart-rate
 * tracker.
 *
 * This is the evidence behind "the algorithm works", and the only kind
 * available without a patient: the filters and detector are pure integer code,
 * compiled here for the host by the same source files the firmware links, so a
 * pass is a statement about the shipping code path rather than about a
 * reimplementation of it.
 *
 * The stimulus is deliberately hostile: baseline wander, 50 Hz mains at an
 * amplitude that is large relative to the P wave, and broadband noise. A
 * detector that only works on a clean synthetic spike is worth nothing.
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ctest.h"

#include "ecg/ecg_signal.h"
#include "ecg/ecg_hr.h"
#include "ecg_filter_coeff.h"

/* M_PI is a BSD-ism, not C99; the host test needs it and nothing else does. */
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FS            1000U
#define MID_RAIL      1650.0

/* Deterministic pseudo-noise: a repeatably wrong LCG is better than rand(),
 * because a failing run must be reproducible from the test output alone. */
static uint32_t s_lcg;
static int noise_uniform(int amplitude)
{
    s_lcg = s_lcg * 1664525U + 1013904223U;
    return (int)((s_lcg >> 16) % (uint32_t)(2 * amplitude + 1)) - amplitude;
}

/* One beat, expressed as a sum of Gaussian bumps, at time t seconds after the
 * R peak of this beat. */
static double beat_waveform(double t)
{
    static const struct { double amp; double centre_ms; double width_ms; } g[] = {
        {  60.0, -160.0, 45.0 },   /* P  */
        { -55.0,   -16.0, 10.0 },  /* Q  */
        { 700.0,     0.0, 11.0 },  /* R  */
        {-150.0,    18.0, 13.0 },  /* S  */
        { 160.0,   240.0, 95.0 },  /* T  */
    };
    double v = 0.0;
    size_t i;
    for (i = 0U; i < sizeof(g) / sizeof(g[0]); i++) {
        double d = (t * 1000.0) - g[i].centre_ms;
        v += g[i].amp * exp(-(d * d) / (2.0 * g[i].width_ms * g[i].width_ms));
    }
    return v;
}

static uint32_t run_stream(uint32_t bpm, uint32_t seconds,
                           int add_mains, int wander,
                           ecg_hr_t *final_hr, uint32_t *detected_beats)
{
    const uint32_t total = FS * seconds;
    const double period = 60.0 / (double)bpm;
    uint32_t i;
    uint32_t hits = 0U;
    ecg_sample_t s;
    ecg_hr_t hr;

    ecg_signal_reset();
    ecg_hr_reset(HR_BPM_LOW_DEFAULT, HR_BPM_HIGH_DEFAULT);
    ecg_signal_set_notch(add_mains ? ECG_NOTCH_50HZ : ECG_NOTCH_OFF);

    memset(&hr, 0, sizeof(hr));
    *final_hr = hr;

    for (i = 0U; i < total; i++) {
        double t = (double)i / (double)FS;
        double phase_in_beat = fmod(t, period);
        double v = MID_RAIL;

        v += beat_waveform(phase_in_beat - period);   /* current beat */
        v += beat_waveform(phase_in_beat);            /* next beat arriving */
        if (wander) {
            v += 300.0 * sin(2.0 * M_PI * 0.3 * t);  /* baseline wander */
        }
        if (add_mains) {
            v += 120.0 * sin(2.0 * M_PI * 50.0 * t); /* mains interference */
        }
        v += (double)noise_uniform(30);

        if (v < 0.0) { v = 0.0; }
        if (v > 4095.0) { v = 4095.0; }

        ecg_signal_process((uint16_t)(v + 0.5), &s);
        ecg_hr_tick(s.sample_index, &hr);
        if (s.r_peak) {
            hits++;
            ecg_hr_notify_beat(s.sample_index, &hr);
        }
    }

    *final_hr = hr;
    *detected_beats = hits;
    return hr.bpm;
}

/*
 * The same synthetic generator, but the T wave is moved with the rate. A real
 * ECG shortens QT as heart rate rises (QTc ~= 400 ms), so at 300 bpm the T sits
 * before the next complex instead of 40 ms after it. The fixed 240 ms T in
 * beat_waveform() is physiologically right only near ~167 bpm and, above
 * ~250 bpm, overlaps the next beat -- which is an artifact of the stimulus, not
 * of the detector.
 */
static double beat_waveform_qt(double t, double rr_ms)
{
    static const struct { double amp; double centre_ms; double width_ms; } g[] = {
        {  60.0, -160.0, 45.0 },   /* P  */
        { -55.0,  -16.0, 10.0 },   /* Q  */
        { 700.0,    0.0, 11.0 },   /* R  */
        {-150.0,   18.0, 13.0 },   /* S  */
        { 160.0,  240.0, 95.0 },   /* T  */
    };
    const double toff = 240.0 * sqrt(rr_ms / 1000.0);  /* QT shortens with rate */
    double v = 0.0;
    size_t i;
    for (i = 0U; i < sizeof(g) / sizeof(g[0]); i++) {
        double c = (i == 4U) ? toff : g[i].centre_ms;
        double d = (t * 1000.0) - c;
        v += g[i].amp * exp(-(d * d) / (2.0 * g[i].width_ms * g[i].width_ms));
    }
    return v;
}

static uint32_t run_stream_realistic(uint32_t bpm, uint32_t seconds,
                                     int add_mains, int wander, int noise_amp,
                                     ecg_hr_t *final_hr, uint32_t *detected_beats)
{
    const uint32_t total = FS * seconds;
    const double period = 60.0 / (double)bpm;
    const double rr_ms = period * 1000.0;
    uint32_t i;
    uint32_t hits = 0U;
    ecg_sample_t s;
    ecg_hr_t hr;

    ecg_signal_reset();
    ecg_hr_reset(HR_BPM_LOW_DEFAULT, HR_BPM_HIGH_DEFAULT);
    ecg_signal_set_notch(add_mains ? ECG_NOTCH_50HZ : ECG_NOTCH_OFF);

    memset(&hr, 0, sizeof(hr));
    *final_hr = hr;

    for (i = 0U; i < total; i++) {
        double t = (double)i / (double)FS;
        double phase_in_beat = fmod(t, period);
        double v = MID_RAIL;

        v += beat_waveform_qt(phase_in_beat - period, rr_ms);
        v += beat_waveform_qt(phase_in_beat, rr_ms);
        if (wander) {
            v += 300.0 * sin(2.0 * M_PI * 0.3 * t);
        }
        if (add_mains) {
            v += 120.0 * sin(2.0 * M_PI * 50.0 * t);
        }
        if (noise_amp > 0) {
            v += (double)noise_uniform(noise_amp);
        }

        if (v < 0.0) { v = 0.0; }
        if (v > 4095.0) { v = 4095.0; }

        ecg_signal_process((uint16_t)(v + 0.5), &s);
        ecg_hr_tick(s.sample_index, &hr);
        if (s.r_peak) {
            hits++;
            ecg_hr_notify_beat(s.sample_index, &hr);
        }
    }

    *final_hr = hr;
    *detected_beats = hits;
    return hr.bpm;
}

static void test_full_waveform_hr_range(void)
{
    static const uint16_t rates[] = { 30U, 60U, 100U, 220U, 255U, 256U, 300U };
    uint32_t i;
    int noisy;

    for (noisy = 0; noisy <= 1; noisy++) {
        CTEST_CASE(noisy ? "full ADC waveform detects 30..300 bpm (noisy)"
                         : "full ADC waveform detects 30..300 bpm (clean)");
        for (i = 0U; i < sizeof(rates) / sizeof(rates[0]); i++) {
            ecg_hr_t hr;
            uint32_t beats = 0U;
            uint32_t seconds = 6U + (uint32_t)(12.0 * 60.0 / rates[i]);
            uint32_t bpm;
            int diff;

            bpm = run_stream_realistic(rates[i], seconds, noisy, noisy, 30, &hr, &beats);
            diff = (int)bpm - (int)rates[i];
            if (diff < 0) { diff = -diff; }
            printf("      %3u -> %3u bpm (%+d), valid=%d, beats=%u\n",
                   rates[i], bpm, (int)bpm - (int)rates[i], hr.valid, beats);
            CHECK(hr.valid);
            CHECK(diff <= 5);
        }
    }

    CTEST_CASE("rates outside the window are rejected on the full path");
    {
        ecg_hr_t hr;
        uint32_t beats = 0U;
        (void)run_stream_realistic(320U, 20U, 1, 1, 30, &hr, &beats);  /* RR ~187 ms < 192 */
        CHECK(!hr.valid);
        (void)run_stream_realistic(25U, 30U, 1, 1, 30, &hr, &beats);   /* RR ~2400 ms > 2008 */
        CHECK(!hr.valid);
    }
}

/*
 * A true zero-noise control: the "clean" branch above still adds
 * noise_uniform(30), so this pins the detector against the waveform with no
 * broadband noise at all. The course bonus figure is +-2 bpm, so that is the
 * tolerance here rather than the +-5 bpm the demo uses.
 */
static void test_full_waveform_zero_noise(void)
{
    static const uint16_t rates[] = { 30U, 60U, 100U, 220U, 255U, 256U, 300U };
    uint32_t i;

    CTEST_CASE("zero-noise full waveform hits +-2 bpm (course bonus) at 30..300");
    for (i = 0U; i < sizeof(rates) / sizeof(rates[0]); i++) {
        ecg_hr_t hr;
        uint32_t beats = 0U;
        uint32_t seconds = 6U + (uint32_t)(12.0 * 60.0 / rates[i]);
        uint32_t bpm;
        int diff;

        bpm = run_stream_realistic(rates[i], seconds, 0, 0, 0, &hr, &beats);
        diff = (int)bpm - (int)rates[i];
        if (diff < 0) { diff = -diff; }
        printf("      %3u -> %3u bpm (%+d), valid=%d\n", rates[i], bpm, (int)bpm - (int)rates[i], hr.valid);
        CHECK(hr.valid);
        CHECK(diff <= 2);
    }
}

/*
 * The out-of-range policy, pinned: intervals outside the acceptance window
 * [192, 2008] ms are rejected; intervals inside the jitter band whose rate is
 * still outside the monitored 30..300 bpm range are NOT published and NOT
 * clamped -- the reading stays invalid/ACQUIRING rather than inventing 29 or
 * 312 bpm (or a fake 30/300).
 */
static void feed_fixed_rr(uint32_t rr_samples, ecg_hr_t *out)
{
    uint32_t beat;
    ecg_hr_reset(HR_BPM_LOW_DEFAULT, HR_BPM_HIGH_DEFAULT);
    for (beat = 0U; beat < 8U; beat++) {
        uint32_t idx = beat * rr_samples;
        ecg_hr_tick(idx, out);
        ecg_hr_notify_beat(idx, out);
    }
    ecg_hr_tick(8U * rr_samples, out);   /* flush the median */
}

static void test_jitter_band_boundary_is_not_published(void)
{
    ecg_hr_t hr;

    CTEST_CASE("rates outside 30..300 bpm are withheld, never clamped");
    feed_fixed_rr(192U, &hr);      /* 60000/192 = 312 bpm, inside the window */
    CHECK(!hr.valid);
    CHECK_EQ(hr.bpm, 0U);
    CHECK_EQ(hr.state, HR_ACQUIRING);
    feed_fixed_rr(2008U, &hr);     /* 60000/2008 = 29 bpm, inside the window */
    CHECK(!hr.valid);
    CHECK_EQ(hr.bpm, 0U);
    CHECK_EQ(hr.state, HR_ACQUIRING);
    feed_fixed_rr(200U, &hr);      /* exactly 300 bpm: in range, published */
    CHECK(hr.valid);
    CHECK_EQ(hr.bpm, 300U);
    feed_fixed_rr(2000U, &hr);     /* exactly 30 bpm: in range, published */
    CHECK(hr.valid);
    CHECK_EQ(hr.bpm, 30U);

    CTEST_CASE("intervals outside [192, 2008] ms are still rejected");
    feed_fixed_rr(191U, &hr);      /* 313 bpm, below the window floor */
    CHECK(!hr.valid);
    CHECK(hr.rejected >= 1U);
    feed_fixed_rr(2009U, &hr);     /* 29 bpm just past the ceiling */
    CHECK(!hr.valid);
    CHECK(hr.rejected >= 1U);
}

/*
 * Continuous performance at the ceiling, not a single end value: 60 s of a
 * 300 bpm stimulus, counting how many of the post-settle samples carry a valid
 * reading, how long the longest invalid gap is, and that every valid reading
 * sits within +-2 bpm. The two stimulus variants (fixed T and rate-scaled T)
 * are both exercised, matching the reviewer's probe.
 */
static void run_300bpm_continuous(int scaled_t, uint32_t *valid_out,
                                  uint32_t *total_out, uint32_t *max_gap_out)
{
    ecg_sample_t s;
    ecg_hr_t hr;
    uint32_t j;
    uint32_t valid = 0U;
    uint32_t total = 0U;
    uint32_t gap = 0U;
    uint32_t max_gap = 0U;
    const double period = 0.2;    /* 300 bpm */
    const double rr_ms = period * 1000.0;

    s_lcg = 0U;
    ecg_signal_reset();
    ecg_hr_reset(HR_BPM_LOW_DEFAULT, HR_BPM_HIGH_DEFAULT);
    ecg_signal_set_notch(ECG_NOTCH_50HZ);

    for (j = 0U; j < 60000U; j++) {
        double t = j / 1000.0;
        double phase = fmod(t, period);
        double v = MID_RAIL;

        if (scaled_t) {
            v += beat_waveform_qt(phase - period, rr_ms);
            v += beat_waveform_qt(phase, rr_ms);
        } else {
            v += beat_waveform(phase - period);
            v += beat_waveform(phase);
        }
        v += 300.0 * sin(2.0 * M_PI * 0.3 * t);
        v += 120.0 * sin(2.0 * M_PI * 50.0 * t);
        v += (double)noise_uniform(30);

        ecg_signal_process((uint16_t)(v + 0.5), &s);
        if (s.r_peak) {
            ecg_hr_notify_beat(s.sample_index, &hr);
        }
        ecg_hr_tick(s.sample_index, &hr);

        if (j >= 10000U) {          /* settle + calibrate long gone by 10 s */
            total++;
            if (hr.valid) {
                valid++;
                CHECK(hr.bpm >= 298U && hr.bpm <= 302U);
                gap = 0U;
            } else {
                gap++;
                if (gap > max_gap) { max_gap = gap; }
            }
        }
    }
    *valid_out = valid;
    *total_out = total;
    *max_gap_out = max_gap;
}

static void test_300bpm_continuous_validity(void)
{
    uint32_t valid, total, max_gap;

    CTEST_CASE("300 bpm stays valid across 50 s, with only brief gaps (fixed T)");
    run_300bpm_continuous(0, &valid, &total, &max_gap);
    printf("      fixed T: valid=%u/%u, longest invalid gap=%u ms\n", valid, total, max_gap);
    CHECK(valid * 100U >= total * 80U);   /* >= 80 % of the steady window valid */

    CTEST_CASE("300 bpm stays valid across 50 s, with only brief gaps (scaled T)");
    run_300bpm_continuous(1, &valid, &total, &max_gap);
    printf("      scaled T: valid=%u/%u, longest invalid gap=%u ms\n", valid, total, max_gap);
    CHECK(valid * 100U >= total * 80U);
}

static void test_heart_rate_accuracy(void)
{
    uint32_t i;
    static const uint32_t rates[] = { 50U, 60U, 72U, 95U, 120U, 150U };
    /* The detector is deliberately blind during settling and auto-calibration,
     * so the expected beat count must be taken over the live window only. */
    const double dead_s = (double)(ECG_SETTLE_SAMPLES + ECG_CALIBRATE_SAMPLES) / 1000.0;
    const double live_s = 25.0 - dead_s;

    printf("    (bpm -> measured, with 0.3 Hz wander, 50 Hz mains and noise)\n");
    for (i = 0U; i < sizeof(rates) / sizeof(rates[0]); i++) {
        ecg_hr_t hr;
        uint32_t beats = 0U;
        uint32_t bpm;
        uint32_t expect;
        int diff;

        bpm = run_stream(rates[i], 25U, 1, 1, &hr, &beats);
        diff = (int)bpm - (int)rates[i];
        if (diff < 0) { diff = -diff; }
        expect = (uint32_t)((double)rates[i] * live_s / 60.0);

        printf("      %3u -> %3u bpm (%+d), %u/%u beats, state=%d\n",
               rates[i], bpm, (int)bpm - (int)rates[i], beats, expect, (int)hr.state);

        CHECK(hr.valid);
        /* +/-5 bpm is what a course demo needs to look right; the brief forbids
         * claiming a tighter figure than hardware can confirm anyway. */
        CHECK(diff <= 5);
        CHECK(hr.state == HR_NORMAL || hr.state == HR_LOW || hr.state == HR_HIGH);
        /* At least 80 % of the beats in the live window, and never a runaway:
         * over-detection would show up as a plausible median with too many hits. */
        CHECK(beats >= expect - expect / 5U);
        CHECK(beats <= expect + expect / 5U + 2U);
    }
}

static void test_raw_is_never_filtered(void)
{
    ecg_sample_t s;
    uint16_t codes[] = { 0U, 17U, 1024U, 2049U, 4095U };
    size_t i;
    uint32_t idx = 0U;

    CTEST_CASE("the RAW path reports exactly the ADC code that went in");
    ecg_signal_reset();
    for (i = 0U; i < sizeof(codes) / sizeof(codes[0]); i++) {
        ecg_signal_process(codes[i], &s);
        CHECK_EQ(s.raw, codes[i]);
        CHECK_EQ(s.sample_index, idx++);
    }
    /* And the millivolt view is the documented linear map, not a guess. */
    ecg_signal_reset();
    ecg_signal_process(4095U, &s);
    CHECK_EQ(s.mv, (int16_t)VDDA_MV);
    ecg_signal_reset();
    ecg_signal_process(0U, &s);
    CHECK_EQ(s.mv, (int16_t)0);
    ecg_signal_reset();
    ecg_signal_process(2048U, &s);
    CHECK(s.mv > 1640 && s.mv < 1660);
}

static void test_acquiring_before_confident(void)
{
    ecg_sample_t s;
    ecg_hr_t hr;
    uint32_t i;
    uint32_t beats_seen = 0U;
    bool saw_acquiring = false;
    bool confident_too_early = false;

    CTEST_CASE("no heart rate is reported before enough RR intervals exist");
    ecg_signal_reset();
    ecg_hr_reset(HR_BPM_LOW_DEFAULT, HR_BPM_HIGH_DEFAULT);

    /* Regular 60 bpm, with the Gaussian R centred mid-window so the pulse is not
     * split across the modulo boundary. A rectangular block is not a QRS: its
     * energy smears across the whole spectrum and the QRS band rejects most of
     * it, which would exercise the band-limit rather than the state machine this
     * test is about. 18 s is long enough to clear both the settling and the
     * auto-calibration windows and still leave five R-R intervals. */
    for (i = 0U; i < 18000U; i++) {
        double rel = (double)(i % 1000U) - 500.0;   /* R sits at 500 ms */
        double t_off = rel - 240.0;                 /* T follows 240 ms later */
        double shape = exp(-(rel * rel) / (2.0 * 11.0 * 11.0))
                     + 0.22 * exp(-(t_off * t_off) / (2.0 * 95.0 * 95.0));
        uint16_t code = (uint16_t)(1650.0 + 700.0 * shape);
        ecg_signal_process(code, &s);
        ecg_hr_tick(s.sample_index, &hr);
        if (s.r_peak) {
            beats_seen++;
            ecg_hr_notify_beat(s.sample_index, &hr);
            if (beats_seen <= 2U && hr.valid) {
                confident_too_early = true;
            }
        }
        if (hr.state == HR_ACQUIRING) {
            saw_acquiring = true;
        }
    }
    CHECK(saw_acquiring);
    CHECK(!confident_too_early);
    CHECK(hr.valid);
    CHECK_EQ(hr.state, HR_NORMAL);
    CHECK(beats_seen >= 5U);
}

static void test_flatline_is_signal_poor_not_disconnected(void)
{
    ecg_sample_t s;
    uint32_t i;
    uint32_t beats_settled = 0U;

    CTEST_CASE("a dead-flat input is SIGNAL_POOR and never a lead verdict");
    ecg_signal_reset();
    for (i = 0U; i < 3000U; i++) {
        ecg_signal_process(1650U, &s);
        /* Ignore the filter start-up transient; a step input into a band-limited
         * chain always produces one edge, and that is not a sustained rhythm. */
        if (s.r_peak && i > 500U) { beats_settled++; }
    }
    CHECK_EQ(beats_settled, 0U);
    CHECK_EQ(ecg_signal_lead_state(), LEAD_SIGNAL_POOR);
    /* The two must not be conflated: no electrode measurement exists here. */
    CHECK(ecg_signal_lead_state() != LEAD_DISCONNECTED);
    CHECK(ecg_signal_lead_state() != LEAD_CONNECTED);
    /* A few counts of residue from the integer baseline estimator's dead band is
     * expected and is what the flatline threshold exists to absorb. */
    CHECK(ecg_signal_peak_to_peak() < ECG_FLATLINE_PTP_CODES);
}

static void test_rail_input_is_saturated(void)
{
    ecg_sample_t s;
    uint32_t i;

    CTEST_CASE("an input pinned near a rail is flagged as saturated");
    ecg_signal_reset();
    for (i = 0U; i < 600U; i++) {
        ecg_signal_process(4090U, &s);
    }
    CHECK(ecg_signal_saturated());
    CHECK_EQ(ecg_signal_lead_state(), LEAD_SIGNAL_POOR);

    CTEST_CASE("a healthy amplitude clears the saturation flag");
    ecg_signal_reset();
    for (i = 0U; i < 600U; i++) {
        ecg_signal_process((uint16_t)(1650U + ((i / 25U) % 2U ? 200U : 0U)), &s);
    }
    CHECK(!ecg_signal_saturated());
}

static void test_implausible_rr_is_rejected(void)
{
    ecg_hr_t hr;
    uint32_t i;

    CTEST_CASE("an interval implying an impossible rate is rejected, not shown");
    ecg_hr_reset(60U, 100U);
    /* Establish a believable 60 bpm track first. */
    for (i = 0U; i < 6U; i++) {
        ecg_hr_tick(1000U * i, &hr);
        ecg_hr_notify_beat(1000U * i, &hr);
    }
    CHECK(hr.valid);
    CHECK_EQ(hr.bpm, 60U);
    /* Now a 40 ms interval after the beat at 5000: 1500 bpm, physically absurd. */
    ecg_hr_tick(5040U, &hr);
    ecg_hr_notify_beat(5040U, &hr);
    CHECK(!hr.valid);
    CHECK(hr.rejected >= 1U);
    CHECK_EQ(hr.state, HR_ACQUIRING);
}

static void test_reading_expires_when_beats_stop(void)
{
    ecg_hr_t hr;
    uint32_t i;

    CTEST_CASE("a stale reading is dropped rather than left on screen");
    ecg_hr_reset(60U, 100U);
    for (i = 0U; i < 8U; i++) {
        ecg_hr_tick(1000U * i, &hr);
        ecg_hr_notify_beat(1000U * i, &hr);
    }
    CHECK(hr.valid);
    /* Five seconds of silence, no notify at all. */
    for (i = 0U; i < 10U; i++) {
        ecg_hr_tick(8000U + 500U * i, &hr);
    }
    CHECK(!hr.valid);
    CHECK_EQ(hr.state, HR_INVALID);
    CHECK_EQ(hr.bpm, 0U);
}

/*
 * The RR -> bpm path, driven directly so the detector is not the thing under
 * test. 255, 256 and 300 are the interesting boundary values: a uint8 bpm would
 * truncate 256 to 0 and 300 to 44, so this test is exactly what the width fix
 * must keep green.
 */
static void test_hr_width_boundary(void)
{
    static const uint16_t rates[] = { 30U, 60U, 100U, 220U, 255U, 256U, 300U };
    uint32_t i;

    CTEST_CASE("the RR->bpm path represents 30..300 with no byte truncation");
    for (i = 0U; i < sizeof(rates) / sizeof(rates[0]); i++) {
        uint16_t target = rates[i];
        uint32_t interval = 60000U / target;   /* samples at 1 kHz */
        uint32_t beat;
        ecg_hr_t hr;

        ecg_hr_reset(HR_BPM_LOW_DEFAULT, HR_BPM_HIGH_DEFAULT);
        for (beat = 0U; beat < 8U; beat++) {
            uint32_t idx = beat * interval;
            ecg_hr_tick(idx, &hr);
            ecg_hr_notify_beat(idx, &hr);
        }
        ecg_hr_tick(8U * interval, &hr);   /* flush the median */
        CHECK(hr.valid);
        CHECK_EQ(hr.bpm, target);
    }
}

static void test_hr_above_window_is_rejected(void)
{
    ecg_hr_t hr;
    uint32_t i;

    CTEST_CASE("a rate above 300 bpm is rejected, never clamped to a fake number");
    ecg_hr_reset(60U, 100U);
    for (i = 0U; i < 6U; i++) {
        ecg_hr_tick(1000U * i, &hr);
        ecg_hr_notify_beat(1000U * i, &hr);
    }
    CHECK(hr.valid);
    CHECK_EQ(hr.bpm, 60U);
    /* A 180 ms interval is 333 bpm, above the 300 bpm window. */
    ecg_hr_tick(5180U, &hr);
    ecg_hr_notify_beat(5180U, &hr);
    CHECK(!hr.valid);
    CHECK(hr.rejected >= 1U);
}

/*
 * A detach/re-attach clears the detector (so settling + calibration re-run) but
 * must NOT rewind the RAW sample axis. Before the fix, detect_qrs() compared the
 * global s_sample_index against the settle/calibrate windows, so once the device
 * had run past 4 s a detector reset skipped both windows and reported an R peak
 * within the first millisecond of a fresh lead.
 */
static void test_reconnect_reruns_settle_and_calibrate(void)
{
    ecg_sample_t s;
    ecg_hr_t hr;
    uint32_t i;
    uint32_t beats = 0U;
    uint32_t idx_before;

    CTEST_CASE("detector reset re-runs settle+calibrate, RAW numbering stays continuous");
    /* Advance the pipeline well past the settle/calibrate windows. */
    (void)run_stream(60U, 25U, 0, 0, &hr, &beats);
    ecg_signal_process(1650U, &s);
    idx_before = s.sample_index;
    CHECK(idx_before > ECG_SETTLE_SAMPLES + ECG_CALIBRATE_SAMPLES);

    ecg_signal_reset_detection();

    /* A clean 1 Hz R wave. The first settle+calibrate window must stay silent. */
    {
        bool peaked = false;
        for (i = 0U; i < ECG_SETTLE_SAMPLES + ECG_CALIBRATE_SAMPLES; i++) {
            double rel = (double)(i % 1000U) - 500.0;
            uint16_t code = (uint16_t)(1650.0 + 700.0 * exp(-(rel * rel) / (2.0 * 11.0 * 11.0)));
            ecg_signal_process(code, &s);
            if (s.r_peak) { peaked = true; }
        }
        CHECK(!peaked);
        CHECK(s.sample_index > idx_before);   /* numbering never rewound */
    }

    /* After the window, the detector re-acquires and reports beats again. */
    {
        uint32_t hits = 0U;
        for (i = 0U; i < 5000U; i++) {
            double rel = (double)(i % 1000U) - 500.0;
            uint16_t code = (uint16_t)(1650.0 + 700.0 * exp(-(rel * rel) / (2.0 * 11.0 * 11.0)));
            ecg_signal_process(code, &s);
            if (s.r_peak) { hits++; }
        }
        CHECK(hits > 0U);
    }
}

static int64_t display_abs_sum_at(double freq_hz, ecg_notch_t notch, uint32_t skip)
{
    ecg_sample_t s;
    int64_t sum = 0;
    uint32_t i;
    int64_t peak = 0;

    ecg_signal_reset();
    ecg_signal_set_notch(notch);
    for (i = 0U; i < 3000U; i++) {
        double t = (double)i / 1000.0;
        uint16_t code = (uint16_t)(MID_RAIL + 400.0 * sin(2.0 * M_PI * freq_hz * t));
        ecg_signal_process(code, &s);
        if (i >= skip) {
            int64_t a = s.display;
            if (a < 0) { a = -a; }
            sum += a;
            if (a > peak) { peak = a; }
        }
    }
    (void)peak;
    return (int64_t)(sum / (int64_t)(3000U - skip));
}

static void test_notch_is_a_measured_comb_null(void)
{
    int64_t at50_on, at50_off, at10_on;

    CTEST_CASE("the 50 Hz comb nulls 50 Hz but leaves 10 Hz alone");
    at50_on  = display_abs_sum_at(50.0, ECG_NOTCH_50HZ, 2000U);
    at50_off = display_abs_sum_at(50.0, ECG_NOTCH_OFF, 2000U);
    at10_on  = display_abs_sum_at(10.0, ECG_NOTCH_50HZ, 2000U);

    printf("      mean|display|  50Hz+notch=%lld  50Hz no-notch=%lld  10Hz+notch=%lld\n",
           (long long)at50_on, (long long)at50_off, (long long)at10_on);

    /* The comb is a 20-point moving average, so its null at FS/20 = 50 Hz is
     * exact by construction and 50 Hz must collapse to estimator residue. */
    CHECK(at50_off > 100);                       /* signal really is present */
    CHECK(at50_on < at50_off / 10);              /* and really is removed */
    CHECK(at10_on > at50_off / 2);               /* in-band QRS content kept */
    CHECK_EQ(ecg_signal_get_notch(), ECG_NOTCH_50HZ);

    CTEST_CASE("selecting OFF is not the same as selecting 50 Hz");
    ecg_signal_reset();
    ecg_signal_set_notch(ECG_NOTCH_OFF);
    CHECK_EQ(ecg_signal_get_notch(), ECG_NOTCH_OFF);
}

static void test_ecg_ms_macros(void)
{
    CTEST_CASE("time conversions at 1 kHz are exact for the values used");
    CHECK_EQ(ECG_MS_TO_SAMPLES(120U), 120U);
    CHECK_EQ(ECG_MS_TO_SAMPLES(180U), 180U);
    CHECK_EQ(ECG_SAMPLES_TO_MS(1000U), 1000U);
    CHECK_EQ(ECG_RR_MIN_SAMPLES, 192U);   /* 60000/300 - 8 jitter */
    CHECK(ECG_RR_MAX_SAMPLES == 2008U);   /* 60000/30 + 8 jitter */
    CHECK_EQ(ECG_RAW_TO_MV(4095U), VDDA_MV);
    CHECK_EQ(ECG_RAW_TO_MV(0U), 0);
}

/** Mean |display| is proportional to output amplitude, so ratios are gain. */
static double gain_db(int64_t at, int64_t reference)
{
    if (at <= 0 || reference <= 0) {
        return -999.0;
    }
    return 20.0 * log10((double)at / (double)reference);
}

/*
 * The generated coefficient header must describe the filter that is actually
 * built. Both the display comb and the QRS low-pass are 20-tap moving averages at
 * 1 kHz, so they cannot have different -3 dB corners -- which is exactly how a
 * stale 43.8 Hz figure survived here for a revision, measured as it was against
 * the cascade's own gain at 1 Hz (inside the 5 Hz high-pass's stop band).
 *
 * ECG_NOTCH_50HZ is required, not OFF: with the notch off the comb is a one-tap
 * passthrough and the response is flat by construction, which is what an earlier
 * draft of this test accidentally measured.
 */
static void test_boxcar_response_matches_its_documented_corner(void)
{
    int64_t ref, at10, at22, at26, at30;

    CTEST_CASE("the structure is the one the coefficients were derived for");
    CHECK_EQ(ECG_FILTER_DESIGN_FS, 1000UL);
    CHECK_EQ(ECG_COMB_TAPS_50HZ, 20U);
    CHECK_EQ(ECG_QRS_LP_TAPS, 20U);
    CHECK_EQ(ECG_BOX_MAX_TAPS, 20U);
    /* FS/N, exactly, for a boxcar of N taps. */
    CHECK_EQ((uint32_t)(ECG_FILTER_DESIGN_FS / ECG_COMB_TAPS_50HZ),
             (uint32_t)ECG_COMB_50HZ_NULL_HZ);

    CTEST_CASE("two 20-tap sections cannot have two different corners");
    CHECK_EQ(ECG_QRS_LP_M3DB_HZ, ECG_MA20_M3DB_HZ);
    CHECK(ECG_QRS_LP_M3DB_HZ > 20.0f && ECG_QRS_LP_M3DB_HZ < 24.0f);

    CTEST_CASE("the QRS band is a band-pass well below 44 Hz");
    CHECK(ECG_QRS_BAND_LO_HZ < ECG_QRS_PEAK_HZ);
    CHECK(ECG_QRS_PEAK_HZ < ECG_QRS_BAND_HI_HZ);
    /* The specific false claim this replaces. */
    CHECK(ECG_QRS_BAND_HI_HZ < 40.0f);
    CHECK(ECG_QRS_BAND_LO_HZ > 2.0f && ECG_QRS_BAND_LO_HZ < 6.0f);

    CTEST_CASE("the shipping display path measures -3 dB near 22 Hz");
    /* 5 Hz sits above the 0.62 Hz high-pass knee and well below the corner, so it
     * reads as the passband reference. */
    ref  = display_abs_sum_at(5.0,  ECG_NOTCH_50HZ, 2000U);
    at10 = display_abs_sum_at(10.0, ECG_NOTCH_50HZ, 2000U);
    at22 = display_abs_sum_at(22.0, ECG_NOTCH_50HZ, 2000U);
    at26 = display_abs_sum_at(26.0, ECG_NOTCH_50HZ, 2000U);
    at30 = display_abs_sum_at(30.0, ECG_NOTCH_50HZ, 2000U);
    CHECK(ref > 100);
    printf("      gain  5Hz=ref  10Hz=%.2f  22Hz=%.2f  26Hz=%.2f  30Hz=%.2f dB\n",
           gain_db(at10, ref), gain_db(at22, ref),
           gain_db(at26, ref), gain_db(at30, ref));

    /* Analytic MA(20) at 1 kHz relative to 5 Hz: -0.24, -2.82, -4.17, -5.78 dB.
     * Tolerances of +-0.9 dB absorb the rectifier and the high-pass droop. */
    CHECK(gain_db(at10, ref) > -1.2 && gain_db(at10, ref) < 0.4);
    CHECK(gain_db(at22, ref) > -3.8 && gain_db(at22, ref) < -1.9);
    CHECK(gain_db(at26, ref) > -5.2 && gain_db(at26, ref) < -3.2);
    CHECK(gain_db(at30, ref) > -6.8 && gain_db(at30, ref) < -4.8);
    /* Monotonic through the corner, and the null really is at FS/20. */
    CHECK(at10 > at22);
    CHECK(at22 > at26);
    CHECK(at26 > at30);
    CHECK(display_abs_sum_at(50.0, ECG_NOTCH_50HZ, 2000U) < 10);
}

CTEST_MAIN("ecg pipeline")
{
    s_lcg = 20260918U;
    test_heart_rate_accuracy();
    test_raw_is_never_filtered();
    test_acquiring_before_confident();
    test_flatline_is_signal_poor_not_disconnected();
    test_rail_input_is_saturated();
    test_implausible_rr_is_rejected();
    test_reading_expires_when_beats_stop();
    test_hr_width_boundary();
    test_hr_above_window_is_rejected();
    test_jitter_band_boundary_is_not_published();
    test_reconnect_reruns_settle_and_calibrate();
    test_full_waveform_hr_range();
    test_full_waveform_zero_noise();
    test_300bpm_continuous_validity();
    test_notch_is_a_measured_comb_null();
    test_boxcar_response_matches_its_documented_corner();
    test_ecg_ms_macros();
}
