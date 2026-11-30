#ifndef CH32M_40KHZDRIVER_SYSTICK_H
#define CH32M_40KHZDRIVER_SYSTICK_H

#include <stdint.h>

#define SYSTICK_PERIOD_MS 2u

/* One count per 2 ms; read as uint32_t and compare with unsigned subtraction. */
extern volatile uint32_t g_systick_2ms;

void SysTick_2ms_Init(void);

#endif
