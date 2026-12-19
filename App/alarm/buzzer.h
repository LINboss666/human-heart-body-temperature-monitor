/**
 * @file    buzzer.h
 * @brief   Alarm buzzer on PA8 (TIM1_CH1, 2.7 kHz square wave).
 *
 * The course brief requires an audible alarm for abnormal body temperature and
 * (advanced item) abnormal heart rate. PA8 is the board's BUZZER_CTRL net; the
 * previous bring-up test drove it with a 2.7 kHz PWM and it sounded, so the same
 * drive is used here. TIM1 is otherwise unused by this firmware (the ADC trigger
 * is TIM3), so no peripheral is taken away from acquisition.
 *
 * The buzzer is active only while the caller reports an alarm; it never latches
 * and never blocks. The pattern is a short beep every second (200 ms on /
 * 800 ms off), which is clearly audible without being a continuous scream.
 */
#ifndef BUZZER_H
#define BUZZER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Configure PA8/TIM1_CH1 and leave the buzzer silent. Call once from App_Init. */
void buzzer_init(void);

/**
 * Drive the alarm pattern. `alarm_active` true while a heart-rate or
 * temperature alarm is present; false silences the output immediately.
 * Call every main-loop pass; never blocks.
 */
void buzzer_poll(uint32_t now_ms, bool alarm_active);

/** True while the buzzer output is currently sounding (diagnostics/tests). */
bool buzzer_is_sounding(void);

#ifdef __cplusplus
}
#endif

#endif /* BUZZER_H */
