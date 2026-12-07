//
// Created by dxxdx on 2026/11/30.
//

#include "BrickDefender.h"
#include "ch32m030.h"
#include "BSP_Clock.h"

// ============================================================================
// 上电防变砖检查，负责采样 PA11 并在按键按下时保留调试入口。
// ============================================================================
// 1. 配置 PA11 上拉输入，每 1 ms 采样一次，共观察 100 ms。
// 2. 任意一次采样为低则驻留，否则等满总启动延时后返回。
// 必须在 1 ms 时基及全局中断启动后调用，全程不接管 PA2/PA3。
void BrickDefender(void)
{
    // 所有节拍均为毫秒；起始时间用于将检测窗口计入总启动延时。
    const uint32_t start = BSP_GetTick1ms();
    uint32_t lastSample = start;
    uint8_t keyLowSeen = 0U;

    // 1. 配置 PA11 上拉输入，每 1 ms 采样一次，共观察 100 ms。
    RCC->PB2PCENR |= (1u << 2);
    (void)RCC->PB2PCENR;
    GPIOA->BSHR = (1u << 11);
    GPIOA->CFGHR = (GPIOA->CFGHR & ~(0xFu << 12)) | (0x8u << 12);

    for(uint32_t sample = 0; sample < BRICKDEFENDER_KEY_SAMPLES; ++sample)
    {
        while((uint32_t)(BSP_GetTick1ms() - lastSample) < 1u)
        {
        }
        lastSample = BSP_GetTick1ms();

        if((GPIOA->INDR & (1u << 11)) == 0)
        {
            keyLowSeen = 1U;
        }
    }

    // 2. 任意一次采样为低则驻留，否则等满总启动延时后返回。
    if(keyLowSeen != 0U)
    {
        while(1)
        {
        }
    }

    // 默认总延时为 300 ms，其中已经包含前面的 100 ms 按键检测。
    while((uint32_t)(BSP_GetTick1ms() - start) < BRICKDEFENDER_DELAY_MS)
    {
    }
}





