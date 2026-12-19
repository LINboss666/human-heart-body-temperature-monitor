/* Host-side stub of Core/Inc/main.h: only the symbol rtc_service.c needs. */
#ifndef MAIN_H
#define MAIN_H

#include "stm32f1xx_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

bool SystemClock_LSE_Ready(void);

#ifdef __cplusplus
}
#endif

#endif /* MAIN_H */
