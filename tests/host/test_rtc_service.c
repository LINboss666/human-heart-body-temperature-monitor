/*
 * Host test for App/rtc_service/rtc_service.c against a minimal HAL stub.
 *
 * This closes the reviewer's gap: the pure calendar math was tested, but the
 * actual rtc_service.c path -- the one that calls HAL_RTC_GetTime/SetTime -- was
 * not, so a missing LSE crystal could leave hrtc.Instance NULL and still be read.
 * Here the service is compiled and run, and the stub counts every HAL RTC read /
 * write, so the test can assert that an unavailable RTC causes none of them.
 */
#include "ctest.h"

#include "rtc_calendar.h"
#include "rtc_service.h"
#include "stm32f1xx_hal.h"

static rtc_datetime_t valid_dt(void)
{
    rtc_datetime_t dt;
    dt.year = 2026U;
    dt.month = 12U;
    dt.day = 15U;
    dt.hour = 12U;
    dt.minute = 0U;
    dt.second = 0U;
    dt.weekday = 0U;
    return dt;
}

/* Boot the service the way main() does: preserve (MX_RTC_Init 0) -> restore
 * (MX_RTC_Init 2) -> init (App_Init). */
static void boot_service(void)
{
    rtc_service_preserve();
    rtc_service_restore();
    rtc_service_init();
}

static void test_lse_missing_does_no_hal_reads(void)
{
    uint32_t reads;
    rtc_datetime_t dt = valid_dt();

    CTEST_CASE("LSE missing: no HAL RTC reads, no writes, SET refused");
    stub_bkup_clear();
    g_lse_ready = 0;
    g_rtc_source = RCC_RTCCLKSOURCE_NO_CLK;
    g_rtc_hw_init = 0;      /* MX_RTC_Init skipped HAL_RTC_Init -> hrtc.Instance NULL */
    stub_rtc_reset();
    boot_service();

    CHECK(!rtc_service_is_available());
    CHECK(!rtc_service_is_valid());
    reads = g_rtc_read_calls;
    CHECK_EQ(reads, 0U);
    /* GET path: a timestamp is never a fake date -- the service reports unset. */
    CHECK_EQ(rtc_service_get_timestamp(), 0U);
    /* SET path: refused, and it must not touch the hardware. */
    CHECK(!rtc_service_set_datetime(&dt));
    CHECK_EQ(g_rtc_read_calls, 0U);
    CHECK_EQ(g_rtc_write_calls, 0U);
}

static void test_lse_present_round_trips(void)
{
    rtc_datetime_t dt = valid_dt();

    CTEST_CASE("LSE present: available, and SET_DATETIME works");
    stub_bkup_clear();
    g_lse_ready = 1;
    g_rtc_source = RCC_RTCCLKSOURCE_LSE;
    g_rtc_hw_init = 1;
    stub_rtc_reset();
    boot_service();

    CHECK(rtc_service_is_available());
    CHECK(!rtc_service_is_valid());   /* nothing set yet */
    CHECK(rtc_service_set_datetime(&dt));
    CHECK(rtc_service_is_valid());
    CHECK(g_rtc_write_calls > 0U);
}

static void test_unavailable_does_not_blank_a_valid_anchor(void)
{
    uint32_t epoch;
    rtc_datetime_t dt = valid_dt();

    CTEST_CASE("unavailable RTC leaves a previously valid anchor intact");

    /* Boot with a working crystal and set the clock -> a valid anchor lands in
     * the backup registers. */
    stub_bkup_clear();
    g_lse_ready = 1;
    g_rtc_source = RCC_RTCCLKSOURCE_LSE;
    g_rtc_hw_init = 1;
    stub_rtc_reset();
    boot_service();
    CHECK(rtc_service_set_datetime(&dt));
    CHECK_EQ(stub_bkup_read(RTC_BKP_DR1), (uint16_t)RTC_ANCHOR_COMMIT_VALID);

    /* Now the crystal disappears. The counter is unreadable but the backup
     * domain still holds the anchor, which must survive the poll. */
    g_lse_ready = 0;
    g_rtc_source = RCC_RTCCLKSOURCE_NO_CLK;
    g_rtc_hw_init = 0;
    stub_rtc_reset();               /* resets the counter, NOT the backup regs */
    boot_service();
    CHECK(!rtc_service_is_available());

    g_tick_ms += 5000U;             /* past RTC_RESYNC_MS */
    rtc_service_poll(g_tick_ms);

    /* The anchor's commit word must still be valid, not blanked: blanking here
     * would throw away a recoverable clock the moment the crystal returns. */
    CHECK_EQ(stub_bkup_read(RTC_BKP_DR1), (uint16_t)RTC_ANCHOR_COMMIT_VALID);
    epoch = rtc_service_get_timestamp();
    CHECK_EQ(epoch, 0U);            /* unavailable -> no invented timestamp */
}

static void test_rsf_timeout_reports_unavailable(void)
{
    CTEST_CASE("an APB sync (RSF) timeout reports unavailable, not LSE-ready");
    stub_bkup_clear();
    g_lse_ready = 1;
    g_rtc_source = RCC_RTCCLKSOURCE_LSE;
    g_rtc_hw_init = 1;
    g_rsf_timeout = 1;      /* RSF never raises -> rtc_sync_before_read() times out */
    g_tick_auto = 1;        /* HAL_GetTick advances so the bounded wait terminates */
    g_tick_ms = 0U;
    stub_rtc_reset();
    boot_service();

    /* LSE is present, but the counter mirror could not be synchronised: the RTC
     * must report unavailable rather than be read through a stale shadow. */
    CHECK(!rtc_service_is_available());
    CHECK(!rtc_service_is_valid());
    CHECK_EQ(rtc_service_get_timestamp(), 0U);

    g_rsf_timeout = 0;
    g_tick_auto = 0;
}

static void test_hal_init_failure_marks_unavailable(void)
{
    uint32_t epoch;
    rtc_datetime_t dt = valid_dt();

    CTEST_CASE("a HAL_RTC_Init failure marks the RTC unavailable and keeps the anchor");
    /* Boot healthy and set the clock so a valid anchor lands. */
    stub_bkup_clear();
    g_lse_ready = 1;
    g_rtc_source = RCC_RTCCLKSOURCE_LSE;
    g_rtc_hw_init = 1;
    g_rsf_timeout = 0;
    g_tick_auto = 0;
    stub_rtc_reset();
    boot_service();
    CHECK(rtc_service_set_datetime(&dt));
    CHECK_EQ(stub_bkup_read(RTC_BKP_DR1), (uint16_t)RTC_ANCHOR_COMMIT_VALID);

    /* Next boot, the peripheral init fails between preserve and restore, exactly
     * as the new rtc.c path does. The counter resets, the anchor does not. */
    g_lse_ready = 1;
    g_rtc_source = RCC_RTCCLKSOURCE_LSE;
    g_rtc_hw_init = 1;
    g_rsf_timeout = 0;
    g_tick_auto = 0;
    stub_rtc_reset();
    rtc_service_preserve();
    rtc_service_mark_unavailable();
    rtc_service_restore();
    rtc_service_init();

    CHECK(!rtc_service_is_available());
    CHECK(!rtc_service_is_valid());
    CHECK_EQ(rtc_service_get_timestamp(), 0U);
    CHECK(!rtc_service_set_datetime(&dt));   /* SET refused, no HAL write */

    /* The stored anchor must survive an unavailable spell. */
    g_tick_ms += 5000U;
    rtc_service_poll(g_tick_ms);
    CHECK_EQ(stub_bkup_read(RTC_BKP_DR1), (uint16_t)RTC_ANCHOR_COMMIT_VALID);
    epoch = rtc_service_get_timestamp();
    CHECK_EQ(epoch, 0U);
}

static void test_anchor_restore_failure_is_not_reasserted(void)
{
    CTEST_CASE("init() does not re-assert validity after an anchor restore fails");
    stub_bkup_clear();
    /* Plant a valid-commit anchor whose epoch is so close to the ceiling that the
     * boot counter's advance makes the reconstruction implausible. */
    stub_bkup_write(RTC_BKP_DR1, RTC_ANCHOR_COMMIT_VALID);
    stub_bkup_write(RTC_BKP_DR2, (uint32_t)RTC_EPOCH_MAX_SECOND - 10U);
    stub_bkup_write(RTC_BKP_DR3, (RTC_EPOCH_MAX_SECOND - 10U) >> 16);
    stub_bkup_write(RTC_BKP_DR4, 0U);   /* anchor.counter = 0 */
    stub_bkup_write(RTC_BKP_DR5, 0U);

    g_lse_ready = 1;
    g_rtc_source = RCC_RTCCLKSOURCE_LSE;
    g_rtc_hw_init = 1;
    g_rsf_timeout = 0;
    g_tick_auto = 0;
    stub_rtc_reset();
    stub_rtc_set_counter(100U);         /* boot counter = 100 -> delta overflows the ceiling */

    boot_service();

    /* restore() refused the implausible delta, and init() must not resurrect it. */
    CHECK(!rtc_service_is_valid());
    CHECK_EQ(rtc_service_get_timestamp(), 0U);
}

CTEST_MAIN("rtc service (HAL stub)")
{
    test_lse_missing_does_no_hal_reads();
    test_lse_present_round_trips();
    test_unavailable_does_not_blank_a_valid_anchor();
    test_rsf_timeout_reports_unavailable();
    test_hal_init_failure_marks_unavailable();
    test_anchor_restore_failure_is_not_reasserted();
}
