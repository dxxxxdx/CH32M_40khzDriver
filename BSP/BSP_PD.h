#ifndef BSP_PD_H
#define BSP_PD_H

#include <stdint.h>

#define WANTED_VOLTAGE 9U

#if (WANTED_VOLTAGE < 5U) || (WANTED_VOLTAGE > 20U)
#error "WANTED_VOLTAGE must be an integer SPR voltage from 5 to 20 V"
#endif

// ============================================================================
// PD 受电端阻塞初始化，负责选择固定电压并确认母线已经稳定。
// ============================================================================
// 1. 配置 PA2/CC3、PA3/CC4，对应 Type-C 接口的 CC1、CC2。
// 2. 阻塞接收 Source_Capabilities，保存所有 PDO，仅选择 SPR 固定电压。
// 3. 优先申请 WANTED_VOLTAGE，单位 V，默认 9 V；缺少该档或申请失败时尝试 5 V。
// 4. 等待 Accept、PS_RDY，并确认实测电压连续 20 ms 位于目标值的 ±20% 内。
// 5. 锁定选定电压，返回后仅由 PD 中断维护协议，不主动切换到其他电压。
// 必须在 BrickDefender 返回、1 ms 时基及电压 ADC 启动后调用一次，全局中断必须开启。
// PA2/PA3 与 SWCLK/SWDIO 共用；接入 Type-C 运行 PD 前，必须物理断开调试器的两根信号线。
// 无 PD 电源在能力等待超时后使用经实测确认的 5 V；无法确认目标电压时驻留并输出故障日志。
// 使用 USBPD1 内置缓冲搬运，不占 DMA1 通道；无 PPS/EPR、角色交换或运行期间重新选档接口。
void BSP_PD_Init_Block(void);

// ============================================================================
// PD 目标电压读取，负责返回上电流程实际锁定的固定档位，单位 mV。
// ============================================================================
// 协商及母线确认完成前返回 0；成功后返回选定档位，包含回退到 5 V 的情况。
// 返回值是目标配置，实测母线电压应当使用 BSP_GetSourceVoltage_mV 读取。
uint32_t BSP_GetPDTargetVoltage_mV(void);

#endif // BSP_PD_H
