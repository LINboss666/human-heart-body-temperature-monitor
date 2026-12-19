#include "lead_state.h"

/*
 * The state machine has two independent debounce timers, both driven by the
 * caller's monotonic millisecond clock:
 *
 *   - an "off" timer: how long LOP or LON has been high (a lead came off). After
 *     LEAD_OFF_CONFIRM_MS the DISCONNECTED verdict is latched, so contact bounce
 *     or a momentary wobble does not drop the reading.
 *   - a "low" timer: how long both inputs have been low (a lead pair is present).
 *     After LEAD_RECONNECT_STABLE_MS the pair may be called CONNECTED (or
 *     SIGNAL_POOR if the waveform is unusable).
 *
 * Heart-rate gating is immediate, not debounced: lead_state_hr_allowed() is
 * false the moment either LO bit reads high, while the DISCONNECTED *state* is
 * only reported after the debounce. That matches the requirement "stop the
 * valid HR at once, confirm the state after a bounded debounce".
 *
 * Subtraction on uint32_t is defined modulo 2^32, which is exactly the wrap the
 * clock itself performs, so no special case is needed for wrap-around.
 */

static bool             s_verified;
static lead_internal_t  s_state;
static bool             s_off_valid;
static uint32_t         s_off_ms;
static bool             s_low_valid;
static uint32_t         s_low_ms;
static bool             s_lo_plus;
static bool             s_lo_minus;

void lead_state_init(bool verified)
{
    s_verified = verified;
    /* A confirmed board still has to prove both leads are low and stable before
     * CONNECTED, so it enters the reconnect wait rather than CONNECTED directly. */
    s_state = verified ? LEAD_INT_RECONNECT_WAIT : LEAD_INT_UNVERIFIED;
    s_off_valid = false;
    s_off_ms = 0U;
    s_low_valid = false;
    s_low_ms = 0U;
    s_lo_plus = false;
    s_lo_minus = false;
}

lead_state_t lead_state_update(bool lop, bool lon, bool signal_poor,
                               uint32_t now_ms)
{
    bool lead_off;

    s_lo_plus = lop;
    s_lo_minus = lon;

    if (!s_verified) {
        s_state = LEAD_INT_UNVERIFIED;
        s_off_valid = false;
        s_low_valid = false;
        return lead_state_wire();
    }

    lead_off = lop || lon;

    /* Maintain the two timers. */
    if (lead_off) {
        if (!s_off_valid) {
            s_off_valid = true;
            s_off_ms = now_ms;
        }
        s_low_valid = false;
    } else {
        s_off_valid = false;
        if (!s_low_valid) {
            s_low_valid = true;
            s_low_ms = now_ms;
        }
    }

    if (lead_off) {
        if ((uint32_t)(now_ms - s_off_ms) >= LEAD_OFF_CONFIRM_MS) {
            s_state = LEAD_INT_DISCONNECTED;
        }
        /* else: still debouncing; keep the current state so a sub-debounce
         * bounce does not flicker DISCONNECTED. HR is already cut by the raw-bit
         * gate in lead_state_hr_allowed(). */
    } else {
        if (s_state == LEAD_INT_DISCONNECTED
            || s_state == LEAD_INT_RECONNECT_WAIT
            || s_state == LEAD_INT_UNVERIFIED) {
            if ((uint32_t)(now_ms - s_low_ms) >= LEAD_RECONNECT_STABLE_MS) {
                s_state = signal_poor ? LEAD_INT_SIGNAL_POOR : LEAD_INT_CONNECTED;
            } else {
                s_state = LEAD_INT_RECONNECT_WAIT;
            }
        } else {
            /* CONNECTED or SIGNAL_POOR: a sub-debounce glitch must not force a
             * full re-settle, so only the signal-quality verdict can move
             * between these two. */
            s_state = signal_poor ? LEAD_INT_SIGNAL_POOR : LEAD_INT_CONNECTED;
        }
    }

    return lead_state_wire();
}

lead_state_t lead_state_wire(void)
{
    switch (s_state) {
    case LEAD_INT_CONNECTED:
        return LEAD_CONNECTED;
    case LEAD_INT_DISCONNECTED:
        return LEAD_DISCONNECTED;
    case LEAD_INT_SIGNAL_POOR:
        return LEAD_SIGNAL_POOR;
    case LEAD_INT_RECONNECT_WAIT:
    case LEAD_INT_UNVERIFIED:
    default:
        /* Both "wiring not confirmed" and "settling after reconnect" have no
         * trustworthy verdict, so the wire carries UNKNOWN -- never a fabricated
         * CONNECTED or DISCONNECTED. The richer state reaches the PC separately
         * (STATUS lead detail) and the OLED. */
        return LEAD_UNKNOWN;
    }
}

lead_internal_t lead_state_internal(void)
{
    return s_state;
}

bool lead_state_hr_allowed(void)
{
    /* Immediate: the raw bits gate first, so a lead-off cuts the reading in the
     * same sample the pin goes high, before the DISCONNECTED debounce settles. */
    return s_verified
        && !s_lo_plus
        && !s_lo_minus
        && s_state == LEAD_INT_CONNECTED;
}

bool lead_state_lo_plus(void)
{
    return s_lo_plus;
}

bool lead_state_lo_minus(void)
{
    return s_lo_minus;
}
