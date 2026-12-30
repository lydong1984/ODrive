#include "board.h"
#include "utils.hpp"

volatile int32_t svpwm_fixed_angle_deg = -1;
volatile uint16_t svpwm_angle_deg = 0;

namespace {
constexpr uint32_t pole_pairs = 1;
constexpr float modulation = 0.6f;
constexpr uint32_t period = TIM_1_8_PERIOD_CLOCKS;
constexpr uint32_t updates_per_second = 1000;
constexpr uint32_t half_cycles = TIM_1_8_CLOCK_HZ / period / updates_per_second;
constexpr uint32_t dead_time_ns = 500;
constexpr uint32_t dead_time_ticks = (uint64_t{TIM_1_8_CLOCK_HZ} * dead_time_ns + 999'999'999) / 1'000'000'000;
constexpr uint16_t index_pin = GPIO_PIN_7;
constexpr uint16_t high_side_pins = GPIO_PIN_9 | GPIO_PIN_11 | GPIO_PIN_13;
constexpr uint16_t low_side_pins = GPIO_PIN_8 | GPIO_PIN_10 | GPIO_PIN_12;
static_assert(pole_pairs > 0 && modulation > 0 && modulation <= sqrt3_by_2);
static_assert(half_cycles > 0 && half_cycles <= 256 && half_cycles % 2 == 0);
static_assert(half_cycles * period * updates_per_second == TIM_1_8_CLOCK_HZ);
static_assert(dead_time_ticks > 0 && dead_time_ticks <= 127, "TIM1 DTG must use linear encoding");

struct CompareValues {
    uint16_t phase_a;
    uint16_t phase_b;
    uint16_t phase_c;
};

CompareValues waveform[360];
uint16_t pending_angle;

uint16_t compare_ticks(float timing) {
    return static_cast<uint16_t>(timing * period + 0.5f);
}

bool build_waveform() {
    for (uint32_t angle = 0; angle < 360; ++angle) {
        float radians = ((angle * pole_pairs) % 360) * (M_PI / 180.0f);
        auto [rise_a, rise_b, rise_c, valid] = SVM(modulation * our_arm_cos_f32(radians),
                                                  modulation * our_arm_sin_f32(radians));
        if (!valid) {
            return false;
        }
        waveform[angle] = {compare_ticks(rise_a), compare_ticks(rise_b), compare_ticks(rise_c)};
    }
    return true;
}

void preload(uint16_t angle) {
    pending_angle = angle;
    TIM1->CCR1 = waveform[angle].phase_a;
    TIM1->CCR2 = waveform[angle].phase_b;
    TIM1->CCR3 = waveform[angle].phase_c;
}

void advance_waveform() {
    svpwm_angle_deg = pending_angle;
    HAL_GPIO_WritePin(GPIOE, index_pin, pending_angle == 0 ? GPIO_PIN_SET : GPIO_PIN_RESET);
    int32_t fixed = svpwm_fixed_angle_deg;
    preload(fixed >= 0 && fixed <= 360 ? fixed % 360 : (pending_angle + 1) % 360);
}
}

extern "C" void TIM1_UP_TIM10_IRQHandler(void) {
    TIM1->SR = ~TIM_SR_UIF;
    advance_waveform();
}

bool svpwm_start(void) {
    if (!build_waveform()) {
        return false;
    }

    __HAL_RCC_GPIOE_CLK_ENABLE();
    __HAL_RCC_TIM1_CLK_ENABLE();
    __HAL_RCC_TIM1_FORCE_RESET();
    __HAL_RCC_TIM1_RELEASE_RESET();
    __HAL_DBGMCU_FREEZE_TIM1();
    GPIO_InitTypeDef gpio{};
    gpio.Pin = index_pin;
    gpio.Mode = GPIO_MODE_OUTPUT_PP;
    gpio.Speed = GPIO_SPEED_FREQ_MEDIUM;
    HAL_GPIO_Init(GPIOE, &gpio);
    gpio.Pin = high_side_pins | low_side_pins;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_PULLDOWN;
    gpio.Alternate = GPIO_AF1_TIM1;
    HAL_GPIO_Init(GPIOE, &gpio);

    TIM1->CR1 = TIM_COUNTERMODE_CENTERALIGNED3 | TIM_CR1_ARPE | TIM_CLOCKDIVISION_DIV1;
    TIM1->BDTR = TIM_BDTR_OSSI | (dead_time_ticks << TIM_BDTR_DTG_Pos);
    TIM1->PSC = 0;
    TIM1->ARR = period;
    TIM1->RCR = half_cycles - 1;
    TIM1->CCMR1 = TIM_OCMODE_PWM2 | TIM_CCMR1_OC1PE | (TIM_OCMODE_PWM2 << 8) | TIM_CCMR1_OC2PE;
    TIM1->CCMR2 = TIM_OCMODE_PWM2 | TIM_CCMR2_OC3PE;
    preload(0);
    TIM1->EGR = TIM_EGR_UG;
    TIM1->SR = 0;
    advance_waveform();

    HAL_NVIC_SetPriority(TIM1_UP_TIM10_IRQn, 5, 0);
    HAL_NVIC_EnableIRQ(TIM1_UP_TIM10_IRQn);
    TIM1->DIER = TIM_DIER_UIE;
    TIM1->CCER = TIM_CCER_CC1E | TIM_CCER_CC1NE |
                 TIM_CCER_CC2E | TIM_CCER_CC2NE |
                 TIM_CCER_CC3E | TIM_CCER_CC3NE;
    TIM1->BDTR |= TIM_BDTR_MOE;
    TIM1->CR1 |= TIM_CR1_CEN;
    return true;
}
