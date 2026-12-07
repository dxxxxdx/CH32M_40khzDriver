/********************************** (C) COPYRIGHT *******************************
 * File Name          : ch32m030_it.c
 * Author             : WCH
 * Version            : V1.0.0
 * Date               : 2024/09/01
 * Description        : Main Interrupt Service Routines.
*********************************************************************************
* Copyright (c) 2021 Nanjing Qinheng Microelectronics Co., Ltd.
* Attention: This software (modified or not) and binary are used for 
* microcontroller manufactured by Nanjing Qinheng Microelectronics.
*******************************************************************************/
#include "ch32m030_it.h"
#include "BSP_Clock.h"
#include "BSP_AnalogDevice/BSP_CurrentDetect.h"

void NMI_Handler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void HardFault_Handler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void SysTick_Handler(void) __attribute__((interrupt("WCH-Interrupt-fast")));

// ============================================================================
// SysTick 中断，负责清除到期标志并更新共享的 1 ms 累计节拍。
// ============================================================================
// 每次清除标志、更新节拍，并软件比较平均电流；超出 1500 mA 时分发故障刹车。
void SysTick_Handler(void)
{
    SysTick->SR = 0;
    ++Systick_1ms;
    const uint32_t current_mA = BSP_GetCurrentAverage_mA();
    if(current_mA > BSP_CURRENT_LIMIT_MA)
        BSP_CurrentDetect_Trip(current_mA);
}

/*********************************************************************
 * @fn      NMI_Handler
 *
 * @brief   This function handles NMI exception.
 *
 * @return  none
 */
void NMI_Handler(void)
{
    while(1)
    {
    }
}

/*********************************************************************
 * @fn      HardFault_Handler
 *
 * @brief   This function handles Hard Fault exception.
 *
 * @return  none
 */
void HardFault_Handler(void)
{
    NVIC_SystemReset();
    while (1)
    {
    }
}


