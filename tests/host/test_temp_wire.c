/*
 * Temperature probe-fault consistency across the published views.
 *
 * The real App/app.c consume_blocks() path is driven with injected DMA blocks
 * (app_harness.c), the real temperature module decimates the 1 kHz stream, and
 * the real serializers are asked for what they would put on the wire:
 *
 *   - STATUS (temp_valid / temp_centi / SFLAG_TEMP(temp_state))
 *   - TEMP_STATUS (temp_centi / temp_state)
 *   - ECG_BATCH tail (temp_centi / SFLAG_TEMP(temp_state))
 *
 * Pins the defect where a shorted probe (ADC <= TEMP_ADC_SHORT_THRESHOLD) was
 * converted by an NTC model to a table-top clamp and published as a valid
 * temperature for the window before the fault latch confirmed. During a probe
 * fault every view must say PROBE_FAULT with no degrees, and recovery must
 * wait for the full four-window healthy run. The shipping model is the PA1
 * 10-point table (34.0 .. 42.5 C, 327 .. 3857 codes).
 *
 * The buzzer is not present in this firmware (PA8 unused; see
 * docs/AD8232_V05_ADAPTATION.md), so there is no buzzer path that could sound
 * a HIGH alarm from a fault; the OLED uses the same diagnostics fields read
 * here through format_temp_text().
 */
#include <stdint.h>
#include <string.h>

#include "ctest.h"
#include "app_harness.h"

#include "app.c"
#include "protocol/protocol_service.c"

static uint16_t temp_flags_field(uint16_t flags)
{
    return (uint16_t)((flags & SFLAG_TEMP_MASK) >> SFLAG_TEMP_SHIFT);
}

static void reset_world(void)
{
    harness_tx_frames = 0U;
    harness_last_type = 0U;
    harness_last_len = 0U;
    harness_last_reason = 0U;
    harness_hello_count = 0U;
    harness_ack_count = 0U;
    harness_nack_count = 0U;
    memset(harness_last_payload, 0, sizeof(harness_last_payload));
    harness_clear_blocks();

    diagnostics_init();
    temperature_init();
    protocol_service_init();
    ecg_signal_reset();
    ecg_hr_reset(HR_BPM_LOW_DEFAULT, HR_BPM_HIGH_DEFAULT);
    lead_state_init(ECG_LEAD_INPUTS_VERIFIED != 0);
}

/* Feed exactly `samples` temperature samples (one averaged window is
 * TEMP_AVERAGE_WINDOW = 100 samples = 100 ms). Blocks are ACQ_FRAMES_PER_BLOCK
 * = 128 samples, so a window boundary does not line up with a DMA block; this
 * helper queues a block of the needed size instead of assuming 1 block = 1
 * window. Keeping the sample count exact is what makes the window-by-window
 * confirm count assertions meaningful at the 100 ms cadence. */
static void feed_temp_samples(uint16_t temp_code, uint32_t samples, uint32_t *index)
{
    static uint16_t words[ACQ_FRAMES_PER_BLOCK * 2U];
    uint16_t i;

    while (samples > 0U) {
        uint16_t n = (samples > ACQ_FRAMES_PER_BLOCK)
                   ? (uint16_t)ACQ_FRAMES_PER_BLOCK : (uint16_t)samples;
        for (i = 0U; i < n; i++) {
            words[i * 2U] = 2048U;
            words[i * 2U + 1U] = temp_code;
        }
        harness_queue_block(words, n, *index);
        *index += n;
        consume_blocks(1000U + *index);
        samples -= n;
    }
}

/* Feed `windows` complete temperature windows (TEMP_AVERAGE_WINDOW samples each). */
static void feed_temp_windows(uint16_t temp_code, uint32_t windows, uint32_t *index)
{
    feed_temp_samples(temp_code, windows * (uint32_t)TEMP_AVERAGE_WINDOW, index);
}

static void expect_all_views_probe_fault(void)
{
    uint16_t flags;
    uint16_t n;
    uint16_t off;

    /* STATUS */
    send_status(2000U);
    CHECK_EQ(harness_last_type, PKT_STATUS);
    CHECK_EQ(harness_last_len, STP_SIZE);
    CHECK_EQ(harness_last_payload[STP_TEMP_VALID], 0U);
    CHECK_EQ(pkt_get_i16(&harness_last_payload[STP_TEMP_CENTI]), 0);
    flags = pkt_get_u16(&harness_last_payload[STP_FLAGS]);
    CHECK_EQ(temp_flags_field(flags), (uint16_t)TEMP_PROBE_FAULT);
    CHECK((flags & SFLAG_TEMP_UNCALIB) == 0U);

    /* TEMP_STATUS */
    send_temp_status(2000U);
    CHECK_EQ(harness_last_type, PKT_TEMP_STATUS);
    CHECK_EQ(harness_last_payload[TEMPP_STATE], (uint8_t)TEMP_PROBE_FAULT);
    CHECK_EQ(pkt_get_i16(&harness_last_payload[TEMPP_CENTI]), 0);

    /* ECG_BATCH tail */
    protocol_service_set_streaming(true);
    {
        ecg_sample_t s;
        ecg_hr_t h;

        memset(&s, 0, sizeof(s));
        memset(&h, 0, sizeof(h));
        s.raw = 2048U;
        s.sample_index = 900000U;
        protocol_service_push_sample(&s, &h);
    }
    send_ecg_batch(2000U);
    CHECK_EQ(harness_last_type, PKT_ECG_BATCH);
    n = harness_last_payload[ECGP_COUNT];
    CHECK(n >= 1U);
    off = ECGP_SIZE(n);
    CHECK_EQ(pkt_get_i16(&harness_last_payload[off + ECGT_TEMP_CENTI]), 0);
    flags = pkt_get_u16(&harness_last_payload[off + ECGT_FLAGS]);
    CHECK_EQ(temp_flags_field(flags), (uint16_t)TEMP_PROBE_FAULT);
    protocol_service_set_streaming(false);
}

static void test_short_fault_is_never_published_as_high(void)
{
    uint32_t index = 0U;
    diagnostics_t *d = diagnostics();

    CTEST_CASE("short band: first window is already fault, never a clamped temperature");
    reset_world();

    /* 2 complete windows (200 samples) of code 100 (short band). The conversion
     * is refused as soon as the average is out of band; the short band is never
     * clamped to a temperature. */
    feed_temp_windows(100U, 2U, &index);
    CHECK_EQ(d->temp_raw, 100U);
    CHECK(!d->temp_valid);
    CHECK_EQ(d->temp_centi, 0);
    CHECK_EQ(d->temp_state, (uint8_t)TEMP_PROBE_FAULT);
    CHECK(d->temp_uncalibrated == false);
    expect_all_views_probe_fault();

    CTEST_CASE("the short fault confirms after two windows and reports no degrees");
    feed_temp_windows(100U, 2U, &index);
    {
        temperature_t t;
        temperature_get(&t);
        CHECK(t.probe_fault);
        CHECK(!t.valid);
        CHECK_EQ(t.state, TEMP_PROBE_FAULT);
        CHECK_EQ(t.centi_c, 0);
    }
    CHECK_EQ(d->temp_state, (uint8_t)TEMP_PROBE_FAULT);
    expect_all_views_probe_fault();

    CTEST_CASE("recovery needs four healthy windows; three keep the fault verdict");
    {
        uint32_t m;
        for (m = 0U; m < TEMP_PROBE_OK_CONFIRM_WINDOWS - 1U; m++) {
            temperature_t t;
            feed_temp_windows(2596U, 1U, &index);   /* PA1 table: 37.0 C */
            temperature_get(&t);
            CHECK(t.probe_fault);
            CHECK(!t.valid);
            CHECK_EQ(t.state, TEMP_PROBE_FAULT);
            CHECK_EQ(d->temp_state, (uint8_t)TEMP_PROBE_FAULT);
            CHECK(!d->temp_valid);
        }
        {
            temperature_t t;
            feed_temp_windows(2596U, 1U, &index);   /* 4th healthy window completes */
            temperature_get(&t);
            CHECK(!t.probe_fault);
            CHECK(t.valid);
            CHECK_EQ(t.state, TEMP_OK);
            CHECK(t.centi_c >= 3685 && t.centi_c <= 3715);
            CHECK(d->temp_valid);
            CHECK_EQ(d->temp_state, (uint8_t)TEMP_OK);
        }
    }
    send_status(3000U);
    CHECK_EQ(harness_last_payload[STP_TEMP_VALID], 1U);
    CHECK_EQ(temp_flags_field(pkt_get_u16(&harness_last_payload[STP_FLAGS])),
             (uint16_t)TEMP_OK);
}

static void test_open_fault_is_never_published_as_temperature(void)
{
    uint32_t index = 0U;
    diagnostics_t *d = diagnostics();

    CTEST_CASE("open band: no temperature and no HIGH from the first window");
    reset_world();
    feed_temp_windows(TEMP_ADC_OPEN_THRESHOLD, 2U, &index);   /* 2 windows at open threshold */
    CHECK_EQ(d->temp_raw, TEMP_ADC_OPEN_THRESHOLD);
    CHECK(!d->temp_valid);
    CHECK_EQ(d->temp_centi, 0);
    CHECK_EQ(d->temp_state, (uint8_t)TEMP_PROBE_FAULT);
    expect_all_views_probe_fault();

    CTEST_CASE("open fault latches after two windows and remains clean through STATUS");
    feed_temp_windows((uint16_t)(TEMP_ADC_OPEN_THRESHOLD + 1U), 2U, &index);
    {
        temperature_t t;
        temperature_get(&t);
        CHECK(t.probe_fault);
        CHECK(!t.valid);
        CHECK_EQ(t.state, TEMP_PROBE_FAULT);
    }
    expect_all_views_probe_fault();
}

CTEST_MAIN("temperature probe fault wire consistency")
{
    test_short_fault_is_never_published_as_high();
    test_open_fault_is_never_published_as_temperature();
}
