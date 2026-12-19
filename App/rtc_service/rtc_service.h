/**
 * @file    rtc_service.h
 * @brief   Wall-clock service over the LSE-backed RTC, with epoch as the
 *          internal representation.
 *
 * Why preserve/restore hooks exist. The CubeMX regeneration that fixed the RTC
 * output (see docs/UPSTREAM.md and commit 488521b) also made MX_RTC_Init() call
 * HAL_RTC_SetTime(00:00:00) and HAL_RTC_SetDate(2000-01-01) unconditionally on
 * every boot. CubeMX 6.17 emits that block with no .ioc switch that turns it off,
 * so rather than hand-editing generated code - which the next regeneration would
 * silently revert - the service captures the clock immediately before the reset
 * and reconstructs it immediately after. The .ioc and the generated code stay
 * mutually consistent, which is the property the Phase 1 brief asks to preserve.
 *
 * What is captured, and why an epoch alone is not enough. The STM32F1 RTC is a
 * 32-bit seconds counter in the backup domain with no calendar in hardware;
 * HAL_RTC_GetTime() folds elapsed days out of that counter into hrtc->DateToUpdate,
 * which is RAM. If only the epoch were saved, a VDD interruption with VBAT still
 * applied would resume at the stored value and silently discard every second the
 * RTC spent counting meanwhile. The service therefore stores an ANCHOR - the epoch
 * paired with the raw counter read at that same instant - and reconstructs
 *
 *     epoch_at_boot = anchor.epoch + (counter_at_boot - anchor.counter)
 *
 * reading the raw counter in preserve(), before CubeMX's SetTime overwrites it.
 * The arithmetic itself is rtc_anchor_restore() in rtc_calendar.c, which is
 * host-tested including the counter-wrap and implausible-delta cases.
 *
 * Three things have to hold for that reading to mean anything, and they are
 * separate:
 *
 *   - The RTC interface must be clocked at all. RCC_BDCR RTCEN is what does that,
 *     and HAL_RCCEx_PeriphCLKConfig() only writes RTCSEL; the HAL sets RTCEN later,
 *     in HAL_RTC_MspInit(). This pre-init path runs before either, so after a real
 *     backup-domain reset nothing would respond: rtc_clock_prepare() enables the
 *     bit (idempotent when it is already set) and refuses to touch RTC registers
 *     when no clock source is selected.
 *   - The APB interface that presents CNTH/CNTL must have re-synchronised with
 *     the RTC core since this reset (the RSF flag). Those registers are
 *     synchronised copies, so a first read after a reset can return the value
 *     latched before it. rtc_sync_before_read() clears RSF and waits, bounded;
 *     if it times out the counter is not read at all and the clock is reported
 *     unset rather than reconstructed from a number nobody observed.
 *   - The anchor itself must not be half-written. F1 backup registers are 16
 *     bits with no transaction across them, so an anchor is published blank
 *     commit first, valid commit last: any power cut mid-update leaves it
 *     undecodable, which costs the clock and cannot invent one. See
 *     rtc_anchor_write().
 *
 * VBAT retention itself is hardware this project has NOT confirmed; see
 * HARDWARE_TEST_PLAN.md. This makes the elapsed interval recoverable if the
 * hardware turns out to hold; it does not claim that it does.
 */
#ifndef RTC_SERVICE_H
#define RTC_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#include "rtc_calendar.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Called from USER CODE BEGIN RTC_Init 0, i.e. before CubeMX's unconditional
 * SetTime/SetDate. Reads the running clock and remembers it if the backup
 * register says the clock was previously initialised.
 */
void rtc_service_preserve(void);

/**
 * Called from USER CODE BEGIN RTC_Init 2, after CubeMX has reset the clock.
 * Restores the saved time when there was one, otherwise installs the default
 * start-of-epoch date and marks the clock as never-set.
 */
void rtc_service_restore(void);

/** Establish the software epoch from the hardware clock. Call after MX_RTC_Init. */
void rtc_service_init(void);

/** Re-sync the software epoch from the hardware clock. Call periodically. */
void rtc_service_poll(uint32_t now_ms);

uint32_t rtc_service_get_timestamp(void);
void     rtc_service_get_datetime(rtc_datetime_t *out);

/**
 * Set both the hardware RTC and the software epoch. Returns false without
 * touching the clock when any field is impossible - 2026-02-30, hour 24, and so
 * on - so a bad packet from the PC cannot corrupt the time.
 */
bool rtc_service_set_datetime(const rtc_datetime_t *dt);
bool rtc_service_set_timestamp(uint32_t epoch);

/**
 * True if this boot could not establish a trustworthy RTC counter reading: either
 * no RTC clock source was selected, or the APB register-synchronisation wait did
 * not complete before its timeout. In both cases CNTH/CNTL were never read, so no
 * elapsed interval exists. Sticky, and queryable only after App_Init(): raise it
 * there rather than from restore(), because diagnostics_init() runs after
 * MX_RTC_Init() and would otherwise erase a code noted during the RTC init.
 */
bool rtc_service_sync_failed(void);

/**
 * False until the user or the PC has set the clock for the first time on this
 * board. True does not mean accurate, only that it was deliberately set.
 */
bool rtc_service_is_valid(void);

/**
 * True only when the RTC hardware is usable this boot (the 32.768 kHz LSE
 * crystal started, the APB interface is clocked, and the register mirror
 * re-synchronised). Distinct from is_valid(): a working crystal with a clock
 * nobody set yet is available but not valid. UI and the GET/SET_RTC commands
 * gate on this so a missing crystal -- or a HAL init failure -- reports
 * "unavailable" rather than a date derived from a zero epoch.
 */
bool rtc_service_is_available(void);

/**
 * True iff rtc_service_preserve() actually read the running counter before
 * MX_RTC_Init's default calendar reset. MX_RTC_Init gates the destructive
 * default write (HAL_RTC_SetTime/SetDate to 2000-01-01) behind this: if the
 * pre-read failed (missing LSE, or the APB sync timed out), writing the default
 * would overwrite a counter we never managed to save, and the backup anchor
 * cannot bring the lost elapsed time back. When false, the default write is
 * skipped and the RTC is reported unavailable, with the counter left intact.
 */
bool rtc_service_clock_captured(void);

/**
 * Called from MX_RTC_Init when HAL_RTC_Init / SetTime / SetDate fail, in place of
 * the generated Error_Handler(). Marks the RTC unavailable for the rest of this
 * boot so no HAL_RTC_* call is made against a half-initialised peripheral, while
 * leaving the backup anchor untouched and sampling/display/serial running.
 */
void rtc_service_mark_unavailable(void);

#ifdef __cplusplus
}
#endif

#endif /* RTC_SERVICE_H */
