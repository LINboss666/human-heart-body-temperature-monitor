/*
 * Integration test for the lead-off -> heart-rate gating and the detector
 * re-prep, compiled against the REAL App/app.c and App/protocol/protocol_service.c
 * (included into this translation unit, exactly as the reviewer's probe did) with
 * gc-sections dropping the genuinely hardware-bound paths.
 *
 * Two bugs this closes, each reproduced here as a failing assertion before the
 * fix and a passing one after:
 *
 *   A  A lead that just dropped left a valid heart rate in the diagnostics
 *      snapshot and the protocol cache until the next DMA block arrived, so a
 *      STATUS / ECG_BATCH built in between carried a stale valid HR.
 *   B  A reconnect that passed through SIGNAL_POOR after a long detach skipped
 *      the detector's settle+calibrate, because the reset was tied to a state
 *      transition that the SIGNAL_POOR -> CONNECTED path never took.
 *
 * It also pins the protocol fixes: GET_RTC on an unset clock is a distinct
 * NACK_RTC_NOT_SET (not a fake 1970), and the first valid command triggers HELLO.
 */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "ctest.h"
#include "app_harness.h"

#include "app.c"
#include "protocol/protocol_service.c"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static void reset_harness(void)
{
    /* Leave any previous test's sampling run before counting frames. */
    App_SamplingStop(SAMPLE_SRC_HOST);
    harness_tx_frames = 0U;
    harness_last_type = 0U;
    harness_last_len = 0U;
    harness_last_reason = 0U;
    harness_status_lead_internal = 0U;
    harness_status_lead_raw = 0U;
    harness_status_hr_bpm = 0U;
    harness_status_hr_valid = false;
    harness_hello_count = 0U;
    harness_ack_count = 0U;
    harness_nack_count = 0U;
    harness_sample_state_count = 0U;
    harness_sample_state_running = 0U;
    harness_sample_state_source = 0U;
}

/* Establish CONNECTED with a believable 75 bpm reading, the way the device does:
 * the RR tracker is fed 8 beats 800 ms apart, then the diagnostics snapshot is
 * refreshed as consume_blocks() would on the next DMA block. */
static void establish_valid_75(void)
{
    ecg_hr_t h;
    uint32_t i;
    diagnostics_t *d = diagnostics();

    diagnostics_init();
    protocol_service_init();
    ecg_signal_reset();
    ecg_hr_reset(HR_BPM_LOW_DEFAULT, HR_BPM_HIGH_DEFAULT);
    lead_state_init(true);

    /* Both leads low from t=0, then 300 ms of stability -> CONNECTED. */
    lead_state_update(false, false, false, 0U);
    lead_state_update(false, false, false, 300U);
    CHECK(lead_state_internal() == LEAD_INT_CONNECTED);
    CHECK(lead_state_hr_allowed());

    memset(&h, 0, sizeof(h));
    for (i = 0U; i < 8U; i++) {
        ecg_hr_notify_beat(1000U + i * 800U, &h);
    }
    CHECK(h.valid);
    CHECK_EQ(h.bpm, 75U);

    /* The snapshot refresh consume_blocks() performs once per block. */
    d->hr_valid = h.valid;
    d->hr_bpm = h.bpm;
    d->hr_state = h.state;
}

static void test_lead_off_revokes_hr_in_the_same_round(void)
{
    CTEST_CASE("a lead going high revokes the published HR immediately, before any new DMA");
    reset_harness();
    establish_valid_75();

    /* LO+ goes high (PB0). The state is still CONNECTED -- the 30 ms debounce has
     * not elapsed -- but the raw-bit gate is already closed. */
    g_gpio_pins = GPIO_PIN_0;
    lead_poll(7000U);
    CHECK(lead_state_internal() == LEAD_INT_CONNECTED);
    CHECK(!ecg_hr_current()->valid);
    send_status(7000U);
    CHECK(!harness_status_hr_valid);
    CHECK_EQ(harness_status_hr_bpm, 0U);

    /* 31 ms later the DISCONNECTED verdict is latched; still no new DMA block,
     * and the STATUS frame built now must still carry no valid HR. */
    lead_poll(7031U);
    CHECK(lead_state_internal() == LEAD_INT_DISCONNECTED);
    send_status(7031U);
    CHECK(!harness_status_hr_valid);
    CHECK_EQ(harness_status_hr_bpm, 0U);
}

static void test_protocol_cache_is_revoked_too(void)
{
    ecg_sample_t tmp;
    ecg_hr_t h;
    uint8_t n;
    uint16_t off;
    uint16_t hr;
    uint8_t st;
    uint16_t flags;

    CTEST_CASE("the pending ECG_BATCH HR cache is cleared the instant the gate closes");
    reset_harness();
    establish_valid_75();

    /* Put one sample in the batch with a valid HR, as a streaming session would. */
    protocol_service_set_streaming(true);
    memset(&h, 0, sizeof(h));
    h.valid = true;
    h.bpm = 75U;
    h.state = HR_NORMAL;
    tmp.raw = 2048U;
    tmp.sample_index = 0U;
    protocol_service_push_sample(&tmp, &h);

    /* Lead drops; the cache is invalidated with no new sample arriving. */
    g_gpio_pins = GPIO_PIN_0;
    lead_poll(7000U);
    lead_poll(7031U);
    CHECK(lead_state_internal() == LEAD_INT_DISCONNECTED);

    /* Flush the half batch and read the trailer back. */
    send_ecg_batch(7031U);
    CHECK_EQ(harness_last_type, PKT_ECG_BATCH);
    n = harness_last_payload[ECGP_COUNT];
    off = ECGP_SIZE(n);
    hr = pkt_get_u16(&harness_last_payload[off + ECGT_HR_BPM]);
    st = harness_last_payload[off + ECGT_HR_STATE];
    flags = pkt_get_u16(&harness_last_payload[off + ECGT_FLAGS]);
    CHECK_EQ(hr, 0U);
    CHECK_EQ(st, (uint8_t)HR_INVALID);
    CHECK((flags & SFLAG_HR_VALID) == 0U);
}

/* A 40 ms wide, 560 ms period square pulse -- the reviewer's gate-timing
 * stimulus. It is NOT a real QRS; it exists only to prove the detector stays
 * silent during the re-prep window and fires after it. */
static uint16_t square_pulse(uint32_t k)
{
    return (k % 600U < 40U) ? 3000U : 2048U;
}

static void test_reconnect_via_signal_poor_reruns_prep(void)
{
    ecg_sample_t s;
    uint32_t k;
    uint32_t peaks_in_prep = 0U;
    uint32_t peaks_after = 0U;

    CTEST_CASE("a reconnect that passes through SIGNAL_POOR re-runs settle+calibrate");
    reset_harness();
    establish_valid_75();

    /* Confirm a detach, and keep the ECG chain running (flat) for 6 s so the
     * detector's own age counter advances well past settle+calibrate. */
    g_gpio_pins = GPIO_PIN_0;
    lead_poll(7000U);
    lead_poll(7031U);
    CHECK(lead_state_internal() == LEAD_INT_DISCONNECTED);
    for (k = 0U; k < 6000U; k++) {
        ecg_signal_process(2048U, &s);
    }

    /* Leads low again, but flat -> SIGNAL_POOR first, then quality recovers. */
    g_gpio_pins = 0U;
    lead_poll(13031U);
    lead_poll(13332U);
    CHECK(lead_state_internal() == LEAD_INT_SIGNAL_POOR);
    for (k = 0U; k < 128U; k++) {
        ecg_signal_process((k < 64U) ? 2048U : 2700U, &s);
    }
    lead_poll(13460U);
    CHECK(lead_state_internal() == LEAD_INT_CONNECTED);
    CHECK(lead_state_hr_allowed());

    /* The settle (2000) + calibrate (2000) window must be silent... */
    for (k = 0U; k < ECG_SETTLE_SAMPLES + ECG_CALIBRATE_SAMPLES; k++) {
        ecg_signal_process(square_pulse(k), &s);
        if (s.r_peak && lead_state_hr_allowed()) {
            peaks_in_prep++;
        }
    }
    CHECK_EQ(peaks_in_prep, 0U);

    /* ...and the detector must re-acquire afterwards. */
    for (k = 0U; k < 2000U; k++) {
        ecg_signal_process(square_pulse(k), &s);
        if (s.r_peak) {
            peaks_after++;
        }
    }
    CHECK(peaks_after > 0U);
}

static void test_direct_reconnect_reruns_prep(void)
{
    ecg_sample_t s;
    uint32_t k;
    uint32_t peaks_in_prep = 0U;

    CTEST_CASE("a direct reconnect (no SIGNAL_POOR) also re-runs settle+calibrate");
    reset_harness();
    establish_valid_75();

    g_gpio_pins = GPIO_PIN_0;
    lead_poll(7000U);
    lead_poll(7031U);
    CHECK(lead_state_internal() == LEAD_INT_DISCONNECTED);
    for (k = 0U; k < 6000U; k++) {
        ecg_signal_process(2048U, &s);
    }

    /* Leads low with a usable (non-flat) signal -> straight to CONNECTED. */
    g_gpio_pins = 0U;
    lead_poll(13031U);
    for (k = 0U; k < 128U; k++) {
        ecg_signal_process((k < 64U) ? 2048U : 2700U, &s);
    }
    lead_poll(13332U);
    CHECK(lead_state_internal() == LEAD_INT_CONNECTED);

    for (k = 0U; k < ECG_SETTLE_SAMPLES + ECG_CALIBRATE_SAMPLES; k++) {
        ecg_signal_process(square_pulse(k), &s);
        if (s.r_peak) {
            peaks_in_prep++;
        }
    }
    CHECK_EQ(peaks_in_prep, 0U);
}

static void rtc_boot(int ready)
{
    g_lse_ready = ready;
    g_rtc_source = ready ? RCC_RTCCLKSOURCE_LSE : RCC_RTCCLKSOURCE_NO_CLK;
    g_rtc_hw_init = ready ? 1U : 0U;
    g_rsf_timeout = 0;
    g_tick_auto = 0;
    stub_bkup_clear();
    stub_rtc_reset();
    rtc_service_preserve();
    rtc_service_restore();
    rtc_service_init();
}

static void test_get_rtc_not_set_is_distinct_from_unavailable(void)
{
    pkt_frame_t cmd;
    uint8_t date[7];

    CTEST_CASE("GET_RTC on an unset clock is NACK_RTC_NOT_SET, not a fake 1970");
    reset_harness();
    diagnostics_init();
    protocol_service_init();
    rtc_boot(1);

    CHECK(rtc_service_is_available());
    CHECK(!rtc_service_is_valid());

    memset(&cmd, 0, sizeof(cmd));
    cmd.type = PKT_GET_RTC;
    cmd.sequence = 1U;
    cmd.length = 0U;
    handle_frame(&cmd, 0U);
    CHECK_EQ(harness_last_type, PKT_NACK);
    CHECK_EQ(harness_last_reason, NACK_RTC_NOT_SET);

    /* A first SET is still accepted and leaves the clock valid. */
    date[0] = 0xEA; date[1] = 0x07;          /* year 2026 */
    date[2] = 12U; date[3] = 15U;            /* Dec 15 */
    date[4] = 12U; date[5] = 0U; date[6] = 0U;
    cmd.type = PKT_SET_RTC;
    cmd.sequence = 2U;
    cmd.length = 7U;
    cmd.payload = date;
    handle_frame(&cmd, 0U);
    CHECK(rtc_service_is_valid());

    /* And GET now answers normally. */
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = PKT_GET_RTC;
    cmd.sequence = 3U;
    cmd.length = 0U;
    handle_frame(&cmd, 0U);
    CHECK_EQ(harness_last_type, PKT_RTC_RESPONSE);
}

static void test_lse_missing_keeps_get_set_unavailable(void)
{
    pkt_frame_t cmd;
    uint8_t date[7];

    CTEST_CASE("GET/SET_RTC stay NACK_RTC_UNAVAILABLE when the LSE is missing");
    reset_harness();
    diagnostics_init();
    protocol_service_init();
    rtc_boot(0);

    CHECK(!rtc_service_is_available());

    memset(&cmd, 0, sizeof(cmd));
    cmd.type = PKT_GET_RTC;
    cmd.sequence = 1U;
    cmd.length = 0U;
    handle_frame(&cmd, 0U);
    CHECK_EQ(harness_last_type, PKT_NACK);
    CHECK_EQ(harness_last_reason, NACK_RTC_UNAVAILABLE);

    date[0] = 0xEA; date[1] = 0x07; date[2] = 12U; date[3] = 15U;
    date[4] = 12U; date[5] = 0U; date[6] = 0U;
    cmd.type = PKT_SET_RTC;
    cmd.sequence = 2U;
    cmd.length = 7U;
    cmd.payload = date;
    handle_frame(&cmd, 0U);
    CHECK_EQ(harness_last_type, PKT_NACK);
    CHECK_EQ(harness_last_reason, NACK_RTC_UNAVAILABLE);
}

static void test_first_command_triggers_hello(void)
{
    uint8_t rx[64];
    uint16_t nr;

    CTEST_CASE("a command that beats the 5 s boot beacon still receives HELLO");
    reset_harness();
    diagnostics_init();
    protocol_service_init();

    nr = pkt_build(rx, sizeof(rx), PKT_START_STREAM, 1U, 300U, NULL, 0U);
    harness_inject(rx, nr);
    protocol_service_poll(300U);

    CHECK(harness_hello_count == 1U);
    CHECK(harness_ack_count >= 1U);
}

static void test_start_stop_stream_drive_sampling(void)
{
    pkt_frame_t cmd;

    CTEST_CASE("PC START_STREAM arms sampling and announces SAMPLE_STATE(host)");
    reset_harness();
    diagnostics_init();
    protocol_service_init();
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = PKT_START_STREAM;
    cmd.sequence = 1U;
    handle_frame(&cmd, 100U);
    CHECK(App_Sampling());
    CHECK(protocol_service_streaming());
    CHECK_EQ(harness_last_type, PKT_ACK);
    CHECK_EQ(harness_sample_state_count, 1U);
    CHECK_EQ(harness_sample_state_running, SAMPLE_STATE_RUNNING);
    CHECK_EQ(harness_sample_state_source, SAMPLE_SRC_HOST);

    CTEST_CASE("PC STOP_STREAM halts sampling and announces SAMPLE_STATE(host)");
    harness_sample_state_count = 0U;
    cmd.type = PKT_STOP_STREAM;
    cmd.sequence = 2U;
    handle_frame(&cmd, 200U);
    CHECK(!App_Sampling());
    CHECK(!protocol_service_streaming());
    CHECK_EQ(harness_last_type, PKT_ACK);
    CHECK_EQ(harness_sample_state_count, 1U);
    CHECK_EQ(harness_sample_state_running, SAMPLE_STATE_STOPPED);
    CHECK_EQ(harness_sample_state_source, SAMPLE_SRC_HOST);

    CTEST_CASE("keypad toggle starts/stops sampling and announces SAMPLE_STATE(local)");
    harness_sample_state_count = 0U;
    App_ToggleSampling();
    CHECK(App_Sampling());
    CHECK(protocol_service_streaming());
    CHECK_EQ(harness_sample_state_running, SAMPLE_STATE_RUNNING);
    CHECK_EQ(harness_sample_state_source, SAMPLE_SRC_LOCAL);
    App_ToggleSampling();
    CHECK(!App_Sampling());
    CHECK(!protocol_service_streaming());
    CHECK_EQ(harness_sample_state_running, SAMPLE_STATE_STOPPED);
    CHECK_EQ(harness_sample_state_source, SAMPLE_SRC_LOCAL);
    CHECK_EQ(harness_sample_state_count, 2U);
}

CTEST_MAIN("lead app integration")
{
    test_start_stop_stream_drive_sampling();
    test_lead_off_revokes_hr_in_the_same_round();
    test_protocol_cache_is_revoked_too();
    test_reconnect_via_signal_poor_reruns_prep();
    test_direct_reconnect_reruns_prep();
    test_get_rtc_not_set_is_distinct_from_unavailable();
    test_lse_missing_keeps_get_set_unavailable();
    test_first_command_triggers_hello();
}
