/* Host-side stub of Core/Inc/rtc.h: the RTC handle the service uses. */
#ifndef RTC_H
#define RTC_H

#include "main.h"
#include "stm32f1xx_hal.h"

extern RTC_HandleTypeDef hrtc;

/* Defined in Core/Src/rtc.c, which the boot test compiles directly so the full
 * MX_RTC_Init call chain is exercised, not just the service functions. */
void MX_RTC_Init(void);

#endif /* RTC_H */
