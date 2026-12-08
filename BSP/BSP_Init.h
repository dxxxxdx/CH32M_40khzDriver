//
// Created by dxxdx on 2026/12/7.
//

#ifndef CH32M_40KHZDRIVER_BSP_INIT_H
#define CH32M_40KHZDRIVER_BSP_INIT_H

#include "BSP_Clock.h"
#include "BSP_GateDriver.h"
#include "BSP_AnalogDevice/BSP_OPA.h"
#include "BSP_PD.h"
#include "BSP_AnalogDevice/BSP_SourceVoltageDetect.h"
#include "BSP_AnalogDevice/BSP_CurrentDetect.h"
#include "BSP_UART.h"

// ============================================================================
// 板级外设统一初始化，负责按依赖顺序配置本板已接入的外设。
// ============================================================================
// 1. 配置 PA7 指示灯并熄灭。
// 2. 初始化日志串口及其 DMA 通道，输出本次复位原因并清除历史标志。
// 3. 初始化电源电压采样通路及 ADC。
// 4. 依次协商PD 20、9、5 V并确认母线；全部失败也返回，保持栅极启动许可关闭。
// 5. 初始化 ISP1/OPA3 电流采样运放模拟通路。
// 6. 按PD最终选定档位及过压、欠压宏开启母线模拟看门狗及连续采样。
// 7. 使用运放标称偏置作为电流零点，启动TIM3每50 us触发的ADC9注入采样。
// 8. 一起初始化栅极预驱 IO 和 TIM1 互补 PWM，默认 40 kHz、800 ns 目标死区，保持输出关闭。
// 必须在启动流程完成时钟、1 ms 时基及防变砖检查后，由 main 上电调用一次。
// 后续已实现的外设初始化应当统一加入此入口，按硬件依赖顺序执行。
void BSP_Init(void);

#endif //CH32M_40KHZDRIVER_BSP_INIT_H
