#include "ch32m030.h"
#include "systick.h"

volatile uint32_t g_systick_2ms = 0;

void SysTick_2ms_Init(void)
{
    SysTick->CTLR = 0;
    NVIC_DisableIRQ(SysTick_IRQn);
    NVIC_ClearPendingIRQ(SysTick_IRQn);

    g_systick_2ms = 0;
    SysTick->CNT = 0;
    SysTick->CMP = SystemCoreClock / (1000u / SYSTICK_PERIOD_MS) - 1u;
    SysTick->SR = 0;

    NVIC_EnableIRQ(SysTick_IRQn);
    /* HCLK clock, count up, auto-reload, interrupt enabled, counter enabled. */
    SysTick->CTLR = (1u << 3) | (1u << 2) | (1u << 1) | (1u << 0);
    /* The startup vector table is ready; the boot delay needs IRQs before main. */
    __enable_irq();
}
