#include "stm32f1xx_hal.h"
#include "rtc.h"

#include <string.h>

/* The RTC handle (normally defined in Core/Src/rtc.c) and the register block.
 * The boot test compiles Core/Src/rtc.c too, which defines hrtc itself, so it
 * builds with -DRTC_STUB_NO_HRTC_DEF to suppress this copy. */
#ifndef RTC_STUB_NO_HRTC_DEF
RTC_HandleTypeDef hrtc;
#endif
RTC_StubRegs g_rtc_regs;

volatile uint32_t g_tick_ms = 0U;
volatile uint32_t g_rtc_source = RCC_RTCCLKSOURCE_LSE;
volatile int      g_lse_ready = 1;
volatile uint32_t g_rtc_read_calls = 0U;
volatile uint32_t g_rtc_write_calls = 0U;
volatile uint32_t g_rtc_hw_init = 1U;
volatile int      g_rsf_timeout = 0;
volatile int      g_tick_auto = 0;
volatile uint32_t g_gpio_pins = 0U;
volatile uint32_t g_rtc_init_calls = 0U;
volatile int      g_rtc_init_fail = 0;
volatile int      g_fail_restore_bin = 0;

/* Backup registers DR1..DR5 (16-bit each), the anchor store. */
static uint16_t s_bkup[6];

bool SystemClock_LSE_Ready(void)
{
    return g_lse_ready != 0;
}

uint32_t HAL_GetTick(void)
{
    /* With g_tick_auto set, every call advances the clock by 1 ms, so a bounded
     * wait (the APB RSF poll) terminates even though no real timer runs. */
    if (g_tick_auto) {
        g_tick_ms++;
    }
    return g_tick_ms;
}

uint32_t HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin)
{
    (void)port;
    return (g_gpio_pins & pin) ? GPIO_PIN_SET : GPIO_PIN_RESET;
}

void HAL_PWR_EnableBkUpAccess(void)
{
}

uint16_t HAL_RTCEx_BKUPRead(RTC_HandleTypeDef *handle, uint32_t reg)
{
    (void)handle;
    return (reg >= 1U && reg <= 5U) ? s_bkup[reg] : 0U;
}

void HAL_RTCEx_BKUPWrite(RTC_HandleTypeDef *handle, uint32_t reg, uint32_t value)
{
    (void)handle;
    if (reg >= 1U && reg <= 5U) {
        s_bkup[reg] = (uint16_t)(value & 0xFFFFU);
    }
}

static uint32_t counter_seconds(void)
{
    return ((g_rtc_regs.CNTH & 0xFFFFU) << 16) | (g_rtc_regs.CNTL & 0xFFFFU);
}

static void set_counter_seconds(uint32_t s)
{
    g_rtc_regs.CNTH = (s >> 16) & 0xFFFFU;
    g_rtc_regs.CNTL = s & 0xFFFFU;
}

HAL_StatusTypeDef HAL_RTC_Init(RTC_HandleTypeDef *handle)
{
    (void)handle;
    g_rtc_init_calls++;
    return g_rtc_init_fail ? HAL_ERROR : HAL_OK;
}

HAL_StatusTypeDef HAL_RTC_GetTime(RTC_HandleTypeDef *handle, RTC_TimeTypeDef *t, uint32_t fmt)
{
    uint32_t s;
    (void)handle;
    (void)fmt;
    g_rtc_read_calls++;
    s = counter_seconds();
    t->Hours = (uint8_t)((s / 3600U) % 24U);
    t->Minutes = (uint8_t)((s / 60U) % 60U);
    t->Seconds = (uint8_t)(s % 60U);
    return HAL_OK;
}

HAL_StatusTypeDef HAL_RTC_GetDate(RTC_HandleTypeDef *handle, RTC_DateTypeDef *d, uint32_t fmt)
{
    uint32_t days;
    (void)handle;
    (void)fmt;
    g_rtc_read_calls++;
    days = counter_seconds() / 86400U;
    /* 2000-01-01 was a Saturday (weekday 6). Days mod 28 keeps the date legal. */
    d->Year = 0U;
    d->Month = 1U;
    d->Date = (uint8_t)(1U + (days % 28U));
    d->WeekDay = (uint8_t)((6U + days) % 7U);
    return HAL_OK;
}

HAL_StatusTypeDef HAL_RTC_SetTime(RTC_HandleTypeDef *handle, RTC_TimeTypeDef *t, uint32_t fmt)
{
    uint32_t s;
    (void)handle;
    g_rtc_write_calls++;
    /* Fault injection: a BIN-format write fails, simulating a restore that the
     * hardware refused, while the BCD default write still succeeds. */
    if (g_fail_restore_bin && fmt == RTC_FORMAT_BIN) {
        return HAL_ERROR;
    }
    s = counter_seconds();
    s = (s / 86400U) * 86400U
      + (uint32_t)t->Hours * 3600U
      + (uint32_t)t->Minutes * 60U
      + (uint32_t)t->Seconds;
    set_counter_seconds(s);
    return HAL_OK;
}

HAL_StatusTypeDef HAL_RTC_SetDate(RTC_HandleTypeDef *handle, RTC_DateTypeDef *d, uint32_t fmt)
{
    (void)handle;
    (void)d;
    g_rtc_write_calls++;
    if (g_fail_restore_bin && fmt == RTC_FORMAT_BIN) {
        return HAL_ERROR;
    }
    return HAL_OK;
}

uint16_t stub_bkup_read(uint32_t reg)
{
    return (reg >= 1U && reg <= 5U) ? s_bkup[reg] : 0U;
}

void stub_bkup_write(uint32_t reg, uint32_t value)
{
    if (reg >= 1U && reg <= 5U) {
        s_bkup[reg] = (uint16_t)(value & 0xFFFFU);
    }
}

void stub_bkup_clear(void)
{
    memset(s_bkup, 0, sizeof(s_bkup));
}

void stub_rtc_reset(void)
{
    hrtc.Instance = g_rtc_hw_init ? (void *)RTC : NULL;
    /* RSF is set only when a clock source is selected and no timeout is being
     * simulated; g_rsf_timeout keeps it low so rtc_sync_before_read() has to give
     * up on its bounded wait. */
    g_rtc_regs.CRL = (g_rtc_source != RCC_RTCCLKSOURCE_NO_CLK && !g_rsf_timeout)
                   ? RTC_FLAG_RSF : 0U;
    g_rtc_regs.CNTH = 0U;
    g_rtc_regs.CNTL = 0U;
    g_rtc_read_calls = 0U;
    g_rtc_write_calls = 0U;
}

void stub_rtc_set_counter(uint32_t seconds)
{
    g_rtc_regs.CNTH = (seconds >> 16) & 0xFFFFU;
    g_rtc_regs.CNTL = seconds & 0xFFFFU;
}
