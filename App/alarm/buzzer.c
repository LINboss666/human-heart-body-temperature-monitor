#include "buzzer.h"

#include "stm32f1xx_hal.h"

#include "app_config.h"

/* TIM1 clock is 72 MHz (APB2, timer x2). 72 MHz / (71+1) = 1 MHz tick;
 * 1 MHz / (369+1) = 2702.7 Hz, a standard piezo/magnetic buzzer tone. */
#define BUZZER_TIM1_PSC       71U
#define BUZZER_TIM1_ARR       369U
#define BUZZER_TIM1_DUTY      185U   /* 50 % of 370 */

static bool     s_ready;
static bool     s_sounding;
static bool     s_was_alarm;
static uint32_t s_alarm_start_ms;

static void buzzer_tone(bool on)
{
    if (!s_ready) {
        return;
    }
    /* PWM mode 1: CCR1 = 0 is a constant low output (silent), CCR1 > 0 drives
     * the square wave. Keeping the counter running avoids a click on start. */
    TIM1->CCR1 = on ? BUZZER_TIM1_DUTY : 0U;
    s_sounding = on;
}

void buzzer_init(void)
{
    GPIO_InitTypeDef gpio;

    s_ready = false;
    s_sounding = false;
    s_was_alarm = false;
    s_alarm_start_ms = 0U;

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_TIM1_CLK_ENABLE();

    /* PA8 -> TIM1_CH1 alternate function push-pull. */
    gpio.Pin = GPIO_PIN_8;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOA, &gpio);

    TIM1->CR1 = 0U;
    TIM1->PSC = BUZZER_TIM1_PSC;
    TIM1->ARR = BUZZER_TIM1_ARR;
    TIM1->CCR1 = 0U;
    /* OC1M = 110 (PWM mode 1), OC1PE = 1 (preload enable). */
    TIM1->CCMR1 = (uint16_t)((6U << 4) | (1U << 3));
    /* CC1E: enable channel 1 output. */
    TIM1->CCER = 0x0001U;
    /* Auto-reload preload so ARR is buffered. */
    TIM1->CR1 = 0x0080U;              /* ARPE */
    TIM1->EGR = 0x0001U;              /* UG: load PSC/ARR shadow */
    TIM1->SR = 0U;
    TIM1->BDTR |= 0x8000U;            /* MOE: main output enable (advanced timer) */
    TIM1->CR1 |= 0x0001U;             /* CEN */

    s_ready = true;
    buzzer_tone(false);
}

void buzzer_poll(uint32_t now_ms, bool alarm_active)
{
    if (!s_ready) {
        return;
    }
    if (!alarm_active) {
        s_was_alarm = false;
        if (s_sounding) {
            buzzer_tone(false);
        }
        return;
    }
    if (!s_was_alarm) {
        s_was_alarm = true;
        s_alarm_start_ms = now_ms;
    }
    {
        uint32_t phase = (now_ms - s_alarm_start_ms) % BUZZER_ALARM_PERIOD_MS;
        bool on = phase < BUZZER_ALARM_ON_MS;
        if (on != s_sounding) {
            buzzer_tone(on);
        }
    }
}

bool buzzer_is_sounding(void)
{
    return s_sounding;
}
