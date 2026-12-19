/*
 * Host tests for the dual-lead (LO+/LO-) state machine.
 *
 * The state machine is pure C with injected lop/lon/signal_poor and a monotonic
 * millisecond clock, so every debounce and reconnect transition is reproducible
 * here without a board. This is the evidence that the "unverified wiring can
 * never report CONNECTED" and "detach/re-attach" rules hold in the shipping
 * code, not in a reimplementation.
 */
#include "ctest.h"

#include "lead/lead_state.h"

/* Feed the same inputs for `ms` milliseconds, advancing the clock by one each
 * sample. Returns the state after the last update. */
static lead_state_t run_ms(bool verified, bool lop, bool lon, bool poor,
                           uint32_t *now, uint32_t ms)
{
    lead_state_t out = LEAD_UNKNOWN;
    uint32_t t;

    for (t = 0U; t < ms; t++) {
        out = lead_state_update(lop, lon, poor, *now);
        (*now)++;
    }
    return out;
}

static void test_unverified_never_reports_connected(void)
{
    uint32_t i;

    CTEST_CASE("unverified wiring: every LO combination stays UNKNOWN, HR never valid");
    lead_state_init(false);
    for (i = 0U; i < 2000U; i++) {
        bool lop = (i / 100U) % 2U;
        bool lon = (i / 200U) % 2U;
        lead_state_t s = lead_state_update(lop, lon, false, i);

        CHECK(s == LEAD_UNKNOWN);
        CHECK(!lead_state_hr_allowed());
        CHECK(lead_state_internal() == LEAD_INT_UNVERIFIED);
    }
}

static void test_connect_needs_stable_wait(void)
{
    uint32_t now = 0U;
    lead_state_t s;

    CTEST_CASE("a confirmed board still waits for the reconnect settle window");
    lead_state_init(true);

    /* Both low for one sample short of the stable window: still waiting. */
    s = run_ms(true, false, false, false, &now, LEAD_RECONNECT_STABLE_MS);
    CHECK(s == LEAD_UNKNOWN);
    CHECK(lead_state_internal() == LEAD_INT_RECONNECT_WAIT);
    CHECK(!lead_state_hr_allowed());

    /* One more sample crosses the window. */
    s = lead_state_update(false, false, false, now++);
    CHECK(s == LEAD_CONNECTED);
    CHECK(lead_state_internal() == LEAD_INT_CONNECTED);
    CHECK(lead_state_hr_allowed());
}

static void test_lead_off_debounce_and_immediate_hr_cut(void)
{
    uint32_t now = 0U;
    lead_state_t s;

    CTEST_CASE("a lead-off cuts HR immediately, then DISCONNECTED after debounce");
    lead_state_init(true);
    (void)run_ms(true, false, false, false, &now, LEAD_RECONNECT_STABLE_MS + 1U);
    CHECK(lead_state_hr_allowed());

    /* LO+ goes high: HR is cut in the same sample... */
    s = lead_state_update(true, false, false, now++);
    CHECK(!lead_state_hr_allowed());
    /* ...but the verdict is not DISCONNECTED until the debounce elapses. */
    CHECK(s == LEAD_CONNECTED);

    s = run_ms(true, true, false, false, &now, LEAD_OFF_CONFIRM_MS);
    CHECK(s == LEAD_DISCONNECTED);
    CHECK(lead_state_lo_plus());
    CHECK(!lead_state_lo_minus());
    CHECK(!lead_state_hr_allowed());
}

static void test_single_and_both_lead_off(void)
{
    uint32_t now = 0U;
    lead_state_t s;

    CTEST_CASE("LO- alone and both leads off are each reported");
    lead_state_init(true);
    (void)run_ms(true, false, false, false, &now, LEAD_RECONNECT_STABLE_MS + 1U);

    /* LO- only. */
    (void)lead_state_update(false, true, false, now++);
    s = run_ms(true, false, true, false, &now, LEAD_OFF_CONFIRM_MS);
    CHECK(s == LEAD_DISCONNECTED);
    CHECK(!lead_state_lo_plus());
    CHECK(lead_state_lo_minus());

    /* Reconnect, then both off. */
    (void)run_ms(true, false, false, false, &now, LEAD_RECONNECT_STABLE_MS + 1U);
    (void)lead_state_update(true, true, false, now++);
    s = run_ms(true, true, true, false, &now, LEAD_OFF_CONFIRM_MS);
    CHECK(s == LEAD_DISCONNECTED);
    CHECK(lead_state_lo_plus());
    CHECK(lead_state_lo_minus());
}

static void test_sub_debounce_bounce_does_not_drop(void)
{
    uint32_t now = 0U;

    CTEST_CASE("a sub-debounce bounce does not force a full reconnect wait");
    lead_state_init(true);
    (void)run_ms(true, false, false, false, &now, LEAD_RECONNECT_STABLE_MS + 1U);
    CHECK(lead_state_hr_allowed());

    /* A 10 ms LO+ glitch, shorter than LEAD_OFF_CONFIRM_MS. */
    (void)run_ms(true, true, false, false, &now, 10U);
    CHECK(lead_state_internal() == LEAD_INT_CONNECTED);

    /* Back low: HR allowed again immediately, no extra settle window. */
    (void)lead_state_update(false, false, false, now++);
    CHECK(lead_state_hr_allowed());
    CHECK(lead_state_wire() == LEAD_CONNECTED);
}

static void test_stable_reconnect_recovers(void)
{
    uint32_t now = 0U;
    lead_state_t s;

    CTEST_CASE("after a confirmed detach, both-low re-runs the stable wait");
    lead_state_init(true);
    (void)run_ms(true, false, false, false, &now, LEAD_RECONNECT_STABLE_MS + 1U);
    CHECK(lead_state_hr_allowed());

    /* Detach (both off), confirm. */
    (void)lead_state_update(true, true, false, now++);
    s = run_ms(true, true, true, false, &now, LEAD_OFF_CONFIRM_MS);
    CHECK(s == LEAD_DISCONNECTED);

    /* Both low again: reconnect wait first, not an instant CONNECTED. */
    s = run_ms(true, false, false, false, &now, LEAD_RECONNECT_STABLE_MS);
    CHECK(lead_state_internal() == LEAD_INT_RECONNECT_WAIT);
    CHECK(!lead_state_hr_allowed());

    s = lead_state_update(false, false, false, now++);
    CHECK(s == LEAD_CONNECTED);
    CHECK(lead_state_hr_allowed());
}

static void test_signal_poor_when_flat(void)
{
    uint32_t now = 0U;
    lead_state_t s;

    CTEST_CASE("both low but flat/saturated is SIGNAL_POOR, HR invalid");
    lead_state_init(true);
    s = run_ms(true, false, false, true, &now, LEAD_RECONNECT_STABLE_MS + 1U);
    CHECK(s == LEAD_SIGNAL_POOR);
    CHECK(!lead_state_hr_allowed());

    /* Signal quality recovers without a new settle window. */
    s = lead_state_update(false, false, false, now++);
    CHECK(s == LEAD_CONNECTED);
    CHECK(lead_state_hr_allowed());
}

static void test_clock_wrap_is_safe(void)
{
    uint32_t now = 0xFFFFFFF0UL;  /* just before the u32 wrap */
    lead_state_t s;

    CTEST_CASE("the debounce uses a wrap-safe monotonic subtraction");
    lead_state_init(true);
    /* Both low across the wrap, well past the stable window. */
    s = run_ms(true, false, false, false, &now, 1000U);
    CHECK(s == LEAD_CONNECTED);
    CHECK(lead_state_hr_allowed());
}

CTEST_MAIN("dual-lead state machine")
{
    test_unverified_never_reports_connected();
    test_connect_needs_stable_wait();
    test_lead_off_debounce_and_immediate_hr_cut();
    test_single_and_both_lead_off();
    test_sub_debounce_bounce_does_not_drop();
    test_stable_reconnect_recovers();
    test_signal_poor_when_flat();
    test_clock_wrap_is_safe();
}
