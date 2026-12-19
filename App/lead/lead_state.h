/**
 * @file    lead_state.h
 * @brief   Dual-lead (LO+ / LO-) hardware lead-off state machine. Pure C, no HAL.
 *
 * The AD8232 front-end drives its LO+ / LO- outputs low while a lead is
 * attached, and the board pulls them to 3V3_A through external 10k resistors, so
 * a read of 1 on either input means that lead is off. The corrected V0.5 wiring
 * is LOP -> PB0 and LON -> PB1 (see app_config.h ECG_LEAD_INPUTS_VERIFIED).
 *
 * This module turns the two raw bits plus the software signal-quality judgement
 * into the four-value wire enum `lead_state_t` (UNKNOWN/CONNECTED/DISCONNECTED/
 * SIGNAL_POOR -- unchanged from protocol.h), while keeping a richer internal
 * state so the OLED and STATUS can distinguish "wiring not confirmed",
 * "reconnect settling", "LO+ off", "LO- off" and "signal poor".
 *
 * The GPIO sampling and the debounce run on a monotonic millisecond clock
 * (HAL_GetTick) so the whole thing is host-testable: the caller injects lop/lon
 * and now_ms, and every transition is reproducible without a board.
 */
#ifndef LEAD_STATE_H
#define LEAD_STATE_H

#include <stdbool.h>
#include <stdint.h>

#include "app_config.h"
#include "protocol/protocol.h"   /* lead_state_t */

#ifdef __cplusplus
extern "C" {
#endif

/** Richer than the wire enum, but never sent verbatim: it maps to lead_state_t. */
typedef enum {
    LEAD_INT_UNVERIFIED = 0,   /**< wiring not confirmed -> wire UNKNOWN */
    LEAD_INT_CONNECTED = 1,    /**< both LO low, stable, signal usable -> CONNECTED */
    LEAD_INT_DISCONNECTED = 2, /**< LO+ / LO- high confirmed -> DISCONNECTED */
    LEAD_INT_RECONNECT_WAIT = 3, /**< both low again, settling -> wire UNKNOWN */
    LEAD_INT_SIGNAL_POOR = 4   /**< both low, stable, flat/saturated -> SIGNAL_POOR */
} lead_internal_t;

/**
 * @param verified true only when ECG_LEAD_INPUTS_VERIFIED is 1 (the user has
 *                 physically confirmed the fly-wiring). False keeps the state
 *                 machine at UNVERIFIED no matter what the pins read.
 */
void lead_state_init(bool verified);

/**
 * Feed one GPIO sample. @p now_ms must be monotonic (HAL_GetTick is fine; the
 * subtraction is wrap-safe). Returns the current wire `lead_state_t`.
 *
 * @param lop  true when the LOP input reads high (LO+ lead off)
 * @param lon  true when the LON input reads high (LO- lead off)
 * @param signal_poor  true when the ECG signal is saturated or flat-lined
 */
lead_state_t lead_state_update(bool lop, bool lon, bool signal_poor,
                               uint32_t now_ms);

/** Current wire state, without advancing time. */
lead_state_t lead_state_wire(void);

/** Current internal state, for the OLED and STATUS detail. */
lead_internal_t lead_state_internal(void);

/** True only when the reading is a usable, confirmed connection. */
bool lead_state_hr_allowed(void);

/** Raw LO+ alarm level (1 = LO+ lead off), for diagnostics. */
bool lead_state_lo_plus(void);

/** Raw LO- alarm level (1 = LO- lead off), for diagnostics. */
bool lead_state_lo_minus(void);

#ifdef __cplusplus
}
#endif

#endif /* LEAD_STATE_H */
