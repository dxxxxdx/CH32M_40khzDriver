//
// Created by dxxdx on 2026/12/7.
//

#include "BSP_Init.h"
#include "log_ch32.h"

// ============================================================================
// 板级外设统一初始化，负责配置指示灯并分发各外设初始化。
// ============================================================================
// 1. 配置 PA7 指示灯并熄灭。
// 2. 分发给 BSP_UART_Init 准备日志发送通路，并记录及清除本次复位原因。
// 3. 分发给 BSP_SourceVoltageDetect_Init 准备电源电压采样。
// 4. 分发给 BSP_PD_Init_Block 协商固定输入电压并等待母线稳定。
// 5. 分发给 BSP_OPA_Init 建立电流采样运放模拟通路。
// 6. 分发给 BSP_SourceVoltageWatchdog_Init，按已锁定 PD 电压开启母线越界保护。
// 7. 分发给 BSP_CurrentDetect_Init 设置标称零点并启动独立的电流采样。
void BSP_Init(void)
{
    // SystemInit 不清除 RCC 复位标志；先保存快照，再为下一次复位清除历史标志。
    const uint32_t resetFlags = RCC->RSTSCKR;
    RCC->RSTSCKR |= RCC_RMVF;
    // 1. 配置 PA7 指示灯并熄灭。
    RCC->PB2PCENR |= RCC_IOPAEN;
    (void)RCC->PB2PCENR;
    GPIOA->BCR = GPIO_Pin_7;
    GPIOA->CFGLR = (GPIOA->CFGLR & ~(0xFU << 28)) | (0x3U << 28);

    // 2. 分发给 BSP_UART_Init 准备日志发送通路，并记录及清除本次复位原因。
    BSP_UART_Init();
    LOG("\r\n[BOOT] RCC_RSTSCKR=");
    LOG_HEX32(resetFlags);
    if((resetFlags & RCC_PORRSTF) != 0U) LOG(" power-on/power-down");
    // 当前 HardFault_Handler 也调用软件复位，不能仅凭此标志认定为主动重启。
    if((resetFlags & RCC_SFTRSTF) != 0U) LOG(" software");
    if((resetFlags & RCC_PINRSTF) != 0U) LOG(" reset-pin");
    if((resetFlags & RCC_WWDGRSTF) != 0U) LOG(" watchdog");
    if((resetFlags & RCC_ADCAWDRSTF) != 0U) LOG(" ADC-watchdog");
    if((resetFlags & RCC_LPWRRSTF) != 0U) LOG(" low-power");
    if((resetFlags & RCC_USBPD1RSTF) != 0U) LOG(" USBPD1");
    LOG_NL();
    LogService(&g_Log);

    // 3. 分发给 BSP_SourceVoltageDetect_Init 准备电源电压采样。
    BSP_SourceVoltageDetect_Init();

    // 4. 分发给 BSP_PD_Init_Block 协商固定输入电压并等待母线稳定。
    BSP_PD_Init_Block();

    // 5. 分发给 BSP_OPA_Init 建立电流采样运放模拟通路。
    BSP_OPA_Init();

    // 6. 分发给 BSP_SourceVoltageWatchdog_Init，按已锁定 PD 电压开启母线越界保护。
    BSP_SourceVoltageWatchdog_Init();

    // 7. 分发给 BSP_CurrentDetect_Init 设置标称零点并启动独立的电流采样。
    BSP_CurrentDetect_Init();
}
