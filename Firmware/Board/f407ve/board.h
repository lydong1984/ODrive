#pragma once

#include "stm32f4xx_hal.h"
#include "cmsis_os.h"
#include <stdbool.h>

#define TIM_TIME_BASE TIM14

#ifdef __cplusplus
extern "C" {
#endif

bool svpwm_start(void);

#ifdef __cplusplus
}
#endif
