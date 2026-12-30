#include "board.h"

#define D2_CLOCK_OK GPIO_PIN_6
#define D3_HEARTBEAT GPIO_PIN_7

extern TIM_HandleTypeDef htim14;
extern void SystemClock_Config(void);

__attribute__((section(".ccmram"), aligned(8))) uint8_t ucHeap[configTOTAL_HEAP_SIZE];
volatile uint32_t debug_heartbeat;

void _init(void) {
}

void TIM8_TRG_COM_TIM14_IRQHandler(void) {
    HAL_TIM_IRQHandler(&htim14);
}

void SysTick_Handler(void) {
    osSystickHandler();
}

void vApplicationIdleHook(void) {
}

static void startup_failed(void) {
    __disable_irq();
    if (__HAL_RCC_TIM1_IS_CLK_ENABLED()) {
        TIM1->BDTR &= ~TIM_BDTR_MOE;
    }
    HAL_GPIO_WritePin(GPIOA, D2_CLOCK_OK, GPIO_PIN_SET);
    HAL_GPIO_WritePin(GPIOA, D3_HEARTBEAT, GPIO_PIN_RESET);
    for (;;) {
        __WFI();
    }
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *name) {
    startup_failed();
}

static void rtos_main(void *argument) {
    if (!svpwm_start()) {
        startup_failed();
    }
    TickType_t next_wake = xTaskGetTickCount();
    for (;;) {
        ++debug_heartbeat;
        HAL_GPIO_TogglePin(GPIOA, D3_HEARTBEAT);
        vTaskDelayUntil(&next_wake, pdMS_TO_TICKS(500));
    }
}

int main(void) {
    HAL_StatusTypeDef hal_status = HAL_Init();
    __HAL_RCC_GPIOA_CLK_ENABLE();
    HAL_GPIO_WritePin(GPIOA, D2_CLOCK_OK | D3_HEARTBEAT, GPIO_PIN_SET);
    GPIO_InitTypeDef leds = {
        .Pin = D2_CLOCK_OK | D3_HEARTBEAT,
        .Mode = GPIO_MODE_OUTPUT_PP,
        .Pull = GPIO_NOPULL,
        .Speed = GPIO_SPEED_FREQ_LOW,
    };
    HAL_GPIO_Init(GPIOA, &leds);
    if (hal_status != HAL_OK) {
        startup_failed();
    }

    SystemClock_Config();
    SystemCoreClockUpdate();
    if (SystemCoreClock != 168000000U || __HAL_RCC_GET_SYSCLK_SOURCE() != RCC_SYSCLKSOURCE_STATUS_PLLCLK) {
        startup_failed();
    }
    HAL_Delay(2);
    HAL_GPIO_WritePin(GPIOA, D2_CLOCK_OK, GPIO_PIN_RESET);

    osThreadDef(heartbeat, rtos_main, osPriorityNormal, 0, 256);
    if (osThreadCreate(osThread(heartbeat), NULL) == NULL) {
        startup_failed();
    }
    osKernelStart();
    startup_failed();
}
