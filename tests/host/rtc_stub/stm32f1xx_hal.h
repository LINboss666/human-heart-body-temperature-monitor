/*
 * Minimal HAL stub so App/rtc_service/rtc_service.c can be compiled and executed
 * on the host. It provides exactly the types, macros and functions that file
 * uses, plus a control surface (g_rtc_source / g_lse_ready / g_rsf_ready /
 * call counters) so a test can drive "LSE missing" and "LSE present" and observe
 * whether any HAL RTC register access happened.
 *
 * This is a test double, NOT a model of the silicon: the point is to prove the
 * service's availability gating, not the crystal start-up.
 */
#ifndef STM32F1XX_HAL_STUB_H
#define STM32F1XX_HAL_STUB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    HAL_OK = 0, HAL_ERROR = 1, HAL_BUSY = 2, HAL_TIMEOUT = 3
} HAL_StatusTypeDef;

typedef struct { uint32_t AsynchPrediv; uint32_t OutPut; } RTC_InitTypeDef;
typedef struct { void *Instance; RTC_InitTypeDef Init; } RTC_HandleTypeDef;

typedef struct { uint8_t Hours; uint8_t Minutes; uint8_t Seconds; } RTC_TimeTypeDef;
typedef struct { uint8_t WeekDay; uint8_t Month; uint8_t Date; uint8_t Year; } RTC_DateTypeDef;

#define RTC_FORMAT_BIN 0x00000000U
#define RTC_FORMAT_BCD 0x00000001U

#define RTC_AUTO_1_SECOND           1U
#define RTC_OUTPUTSOURCE_NONE       0U
#define RTC_WEEKDAY_MONDAY          1U
#define RTC_MONTH_JANUARY           1U

#define RTC_BKP_DR1 1U
#define RTC_BKP_DR2 2U
#define RTC_BKP_DR3 3U
#define RTC_BKP_DR4 4U
#define RTC_BKP_DR5 5U

#define RTC_TIMEOUT_VALUE 1000U

#define RCC_RTCCLKSOURCE_NO_CLK 0U
#define RCC_RTCCLKSOURCE_LSE    1U

#define RTC_FLAG_RSF     0x20U
#define RTC_CNTH_RTC_CNT 0xFFFFU
#define RTC_CNTL_RTC_CNT 0xFFFFU

/* GPIO, for the app-level lead-poll harness. */
#define GPIO_PIN_0      ((uint16_t)0x0001U)
#define GPIO_PIN_1      ((uint16_t)0x0002U)
#define GPIO_PIN_RESET  0U
#define GPIO_PIN_SET    1U
typedef struct { int unused; } GPIO_TypeDef;
#define GPIOB ((GPIO_TypeDef *)0x48000400U)
uint32_t HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin);

/* Clock/power enable macros are no-ops on the host. */
#define __HAL_RCC_PWR_CLK_ENABLE()   do { } while (0)
#define __HAL_RCC_BKP_CLK_ENABLE()   do { } while (0)
#define __HAL_RCC_RTC_ENABLE()       do { } while (0)
#define __HAL_RCC_RTC_DISABLE()      do { } while (0)
#define __HAL_RCC_GET_RTC_SOURCE()   (g_rtc_source)

/* The RTC register block, so ``RTC->CRL`` / ``CNTH`` / ``CNTL`` compile. */
typedef struct {
    volatile uint32_t CRL;
    volatile uint32_t CNTH;
    volatile uint32_t CNTL;
} RTC_StubRegs;

extern RTC_StubRegs g_rtc_regs;
#define RTC (&g_rtc_regs)

/* CLEAR_BIT is a no-op here: the RSF flag is controlled by g_rsf_ready, and the
 * service's clear-then-poll re-acquires it from the register read below. */
#define CLEAR_BIT(reg, bit) ((void)(reg), (void)(bit))

/* ---- HAL functions rtc_service.c / rtc.c call ---- */
uint32_t HAL_GetTick(void);
void     HAL_PWR_EnableBkUpAccess(void);
HAL_StatusTypeDef HAL_RTC_Init(RTC_HandleTypeDef *hrtc);
uint16_t HAL_RTCEx_BKUPRead(RTC_HandleTypeDef *hrtc, uint32_t reg);
void     HAL_RTCEx_BKUPWrite(RTC_HandleTypeDef *hrtc, uint32_t reg, uint32_t value);
HAL_StatusTypeDef HAL_RTC_SetTime(RTC_HandleTypeDef *hrtc, RTC_TimeTypeDef *t, uint32_t fmt);
HAL_StatusTypeDef HAL_RTC_SetDate(RTC_HandleTypeDef *hrtc, RTC_DateTypeDef *d, uint32_t fmt);
HAL_StatusTypeDef HAL_RTC_GetTime(RTC_HandleTypeDef *hrtc, RTC_TimeTypeDef *t, uint32_t fmt);
HAL_StatusTypeDef HAL_RTC_GetDate(RTC_HandleTypeDef *hrtc, RTC_DateTypeDef *d, uint32_t fmt);

/* ---- test control surface ---- */
extern volatile uint32_t g_tick_ms;        /* drives HAL_GetTick() */
extern volatile uint32_t g_rtc_source;     /* RCC_RTCCLKSOURCE_* */
extern volatile int      g_lse_ready;      /* drives SystemClock_LSE_Ready() */
extern volatile uint32_t g_rtc_read_calls; /* HAL_RTC_GetTime/GetDate count */
extern volatile uint32_t g_rtc_write_calls;/* HAL_RTC_SetTime/SetDate count */
extern volatile uint32_t g_rtc_hw_init;    /* 1 -> hrtc.Instance was set (MX_RTC_Init ran) */
extern volatile int      g_rsf_timeout;    /* 1 -> RSF never raises, sync must time out */
extern volatile int      g_tick_auto;      /* 1 -> HAL_GetTick() advances by 1 each call */
extern volatile uint32_t g_gpio_pins;      /* bit0 = PB0, bit1 = PB1, for HAL_GPIO_ReadPin */
extern volatile uint32_t g_rtc_init_calls; /* HAL_RTC_Init invocation count */
extern volatile int      g_rtc_init_fail;  /* 1 -> HAL_RTC_Init returns HAL_ERROR */
extern volatile int      g_fail_restore_bin; /* 1 -> BIN-format SetTime/SetDate returns HAL_ERROR */

uint16_t stub_bkup_read(uint32_t reg);
void     stub_bkup_write(uint32_t reg, uint32_t value);
void     stub_bkup_clear(void);
void     stub_rtc_reset(void);
void     stub_rtc_set_counter(uint32_t seconds);

#endif /* STM32F1XX_HAL_STUB_H */
