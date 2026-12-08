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
#include "BSP_GateDriver.h"
#include "BSP_FaultLog.h"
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
    // 零漂负读数保留为有符号值，保护仅比较正向 1500 mA 门限。
    const int32_t current_mA = BSP_GetCurrentAverage_mA();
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

// ============================================================================
// HardFault 终止入口，负责先刹车，再分发现场保存及阻塞日志输出。
// ============================================================================
// 1. 第一时间分发给 BSP_GateDriver_Brake，撤销 PWM 输出及自动恢复。
// 2. 分发给 BSP_FaultLogAndHalt 保存及打印 mcause/mepc/mtval/mstatus，永久等待复位。
// 入口不持有局部缓冲或长期寄存器，避免在刹车前生成软件压栈。
void HardFault_Handler(void)
{
    // 1. 串口和异常现场是否正常，都不影响先执行硬件刹车。
    BSP_GateDriver_Brake();
    // 2. 现场输出不会返回，不依赖 LogService、DMA 或 SysTick。
    BSP_FaultLogAndHalt();
}
