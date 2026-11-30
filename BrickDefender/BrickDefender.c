//
// Created by dxxdx on 2026/11/30.
//

#include "BrickDefender.h"
#include "ch32m030.h"
#include "systick.h"

void BrickDefender(void)
{
    const uint32_t start = g_systick_2ms;
    const uint32_t delay_ticks =
        (BRICKDEFENDER_DELAY_MS + SYSTICK_PERIOD_MS - 1u) / SYSTICK_PERIOD_MS;
    uint32_t last_sample = start;
    uint32_t key_low_seen = 0;

    /* Configure PA11 only: enable GPIOA, select pull-up, input CNF=10/MODE=00. */
    RCC->PB2PCENR |= (1u << 2);
    (void)RCC->PB2PCENR;
    GPIOA->BSHR = (1u << 11);
    GPIOA->CFGHR = (GPIOA->CFGHR & ~(0xFu << 12)) | (0x8u << 12);

    /* Take one fresh sample per 2 ms tick, for a 100 ms power-on window. */
    for(uint32_t sample = 0; sample < BRICKDEFENDER_KEY_SAMPLES; ++sample)
    {
        while((uint32_t)(g_systick_2ms - last_sample) < 1u)
        {
        }
        last_sample = g_systick_2ms;

        if((GPIOA->INDR & (1u << 11)) == 0)
        {
            key_low_seen = 1;
        }
    }

    /* Latch any low sample until reset; never reach main or reclaim CC pins. */
    if(key_low_seen != 0)
    {
        while(1)
        {
        }
    }

    /* The 100 ms sampling window is included in the total 2000 ms delay. */
    while((uint32_t)(g_systick_2ms - start) < delay_ticks)
    {
    }
}





