#include "ch32m030.h"
#include "systick.h"

int main(void)
{
    /* Enable the GPIOA peripheral clock. */
    RCC->PB2PCENR |= (1u << 2);
    (void)RCC->PB2PCENR;

    /* PA7: initially low, general-purpose push-pull output. */
    GPIOA->BCR = (1u << 7);
    GPIOA->CFGLR = (GPIOA->CFGLR & ~(0xFu << 28)) | (0x3u << 28);

    /* Startup already owns SysTick; 250 ticks correspond to 500 ms. */
    uint32_t blink_start = g_systick_2ms;

    while(1)
    {
        uint32_t now = g_systick_2ms;
        if((uint32_t)(now - blink_start) >= (500u / SYSTICK_PERIOD_MS))
        {
            blink_start = now;
            GPIOA->OUTDR ^= (1u << 7);
        }
    }
}
