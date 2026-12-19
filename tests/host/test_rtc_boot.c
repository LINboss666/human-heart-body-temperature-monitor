/*
 * Full MX_RTC_Init call-chain test with fault injection.
 *
 * The other RTC test (test_rtc_service.c) calls the service functions directly;
 * this one compiles the REAL Core/Src/rtc.c alongside rtc_service.c and drives
 * MX_RTC_Init() itself, so the interplay between the generated default calendar
 * write and the service's preserve/restore is covered. It pins the two boot
 * fault branches the third review found:
 *
 *   1. APB sync (RSF) times out during preserve(), then HAL_RTC_Init retries
 *      OK. The default calendar write must be skipped, so the running counter
 *      (which was never saved) is not destroyed by 2000-01-01.
 *   2. The default init succeeds but the restore's BIN write fails. The clock
 *      must not be reported valid (that put 2000-01-01 on screen) and no new
 *      anchor may be committed from the unconfirmed pair.
 *
 * Built with -DRTC_STUB_NO_HRTC_DEF so rtc_stub.c leaves hrtc to rtc.c.
 */
#include "ctest.h"

#include "stm32f1xx_hal.h"
#include "rtc.h"
#include "rtc_service.h"
#include "rtc_calendar.h"

static uint32_t counter_now(void)
{
    return ((g_rtc_regs.CNTH & 0xFFFFU) << 16) | (g_rtc_regs.CNTL & 0xFFFFU);
}

static void fresh_stub(void)
{
    g_tick_ms = 0U;
    g_tick_auto = 0;
    g_rsf_timeout = 0;
    g_rtc_init_fail = 0;
    g_fail_restore_bin = 0;
    g_lse_ready = 1;
    g_rtc_source = RCC_RTCCLKSOURCE_LSE;
    g_rtc_hw_init = 1;
    stub_bkup_clear();
    stub_rtc_reset();
    g_rtc_read_calls = 0U;
    g_rtc_write_calls = 0U;
    g_rtc_init_calls = 0U;
}

static void set_2026_12_15_1200(void)
{
    rtc_datetime_t t;
    t.year = 2026U;
    t.month = 12U;
    t.day = 15U;
    t.hour = 12U;
    t.minute = 0U;
    t.second = 0U;
    t.weekday = 0U;
    CHECK(rtc_service_set_datetime(&t));
}

static void test_rsf_timeout_skips_destructive_default_write(void)
{
    CTEST_CASE("RSF timeout: default calendar write skipped, counter preserved");
    fresh_stub();
    g_rsf_timeout = 1;
    g_tick_auto = 1;
    stub_rtc_reset();            /* CRL = 0 -> sync will time out */
    stub_rtc_set_counter(43210U);
    g_rtc_write_calls = 0U;
    g_rtc_init_calls = 0U;

    MX_RTC_Init();
    rtc_service_init();

    CHECK(!rtc_service_is_available());
    CHECK(rtc_service_sync_failed());
    CHECK(!rtc_service_clock_captured());
    /* The retry attempted HAL init, but wrote no default calendar. */
    CHECK_EQ(g_rtc_init_calls, 1U);
    CHECK_EQ(g_rtc_write_calls, 0U);
    CHECK_EQ(counter_now(), 43210U);
}

static void test_failed_restore_write_does_not_publish_valid(void)
{
    uint16_t a_commit, a_elo, a_ehi, a_clo, a_chi;
    rtc_datetime_t got;

    CTEST_CASE("failed saved-clock write: not valid, anchor not re-committed");
    fresh_stub();
    MX_RTC_Init();
    rtc_service_init();
    set_2026_12_15_1200();

    /* Snapshot the anchor written by the successful SET. */
    a_commit = stub_bkup_read(RTC_BKP_DR1);
    a_elo = stub_bkup_read(RTC_BKP_DR2);
    a_ehi = stub_bkup_read(RTC_BKP_DR3);
    a_clo = stub_bkup_read(RTC_BKP_DR4);
    a_chi = stub_bkup_read(RTC_BKP_DR5);
    CHECK_EQ(a_commit, (uint16_t)RTC_ANCHOR_COMMIT_VALID);

    /* Counter has advanced 10 s since the anchor; now the restore write fails. */
    stub_rtc_set_counter(43210U);
    g_fail_restore_bin = 1;

    MX_RTC_Init();
    rtc_service_init();

    CHECK(rtc_service_is_available());
    CHECK(!rtc_service_is_valid());          /* never publish a valid clock */
    CHECK_EQ(rtc_service_get_timestamp(), 0U);

    /* The unconfirmed pair must not have been committed over the good anchor. */
    CHECK_EQ(stub_bkup_read(RTC_BKP_DR2), a_elo);
    CHECK_EQ(stub_bkup_read(RTC_BKP_DR3), a_ehi);
    CHECK_EQ(stub_bkup_read(RTC_BKP_DR4), a_clo);
    CHECK_EQ(stub_bkup_read(RTC_BKP_DR5), a_chi);

    /* And the API reports the date as unset, not as the HAL default 2000-01-01. */
    rtc_service_get_datetime(&got);
    CHECK(got.year != 2000U);
}

static void test_normal_recovery_after_default_init(void)
{
    CTEST_CASE("normal recovery: default init then restore re-commits a valid clock");
    fresh_stub();
    MX_RTC_Init();
    rtc_service_init();
    set_2026_12_15_1200();

    /* One hour of VBAT-only running: the counter advances, the anchor does not. */
    stub_rtc_set_counter(43200U + 3600U);
    g_fail_restore_bin = 0;

    MX_RTC_Init();
    rtc_service_init();

    CHECK(rtc_service_is_available());
    CHECK(rtc_service_is_valid());
    CHECK(rtc_service_get_timestamp() != 0U);
    /* The success path did re-anchor the reconstructed clock. */
    CHECK_EQ(stub_bkup_read(RTC_BKP_DR1), (uint16_t)RTC_ANCHOR_COMMIT_VALID);
}

static void test_hal_init_failure_keeps_anchor_and_runs(void)
{
    CTEST_CASE("HAL_RTC_Init failure: unavailable, no writes, keeps running");
    fresh_stub();
    g_rtc_init_fail = 1;

    MX_RTC_Init();
    rtc_service_init();

    CHECK(!rtc_service_is_available());
    CHECK(!rtc_service_is_valid());
    CHECK_EQ(g_rtc_write_calls, 0U);
}

CTEST_MAIN("rtc boot chain (MX_RTC_Init + HAL stub)")
{
    test_rsf_timeout_skips_destructive_default_write();
    test_failed_restore_write_does_not_publish_valid();
    test_normal_recovery_after_default_init();
    test_hal_init_failure_keeps_anchor_and_runs();
}
