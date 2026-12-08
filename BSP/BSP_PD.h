#ifndef BSP_PD_H
#define BSP_PD_H

#include <stdint.h>

// 上电固定档位优先级，单位 V：20 → 9 → 5；缺档、拒绝或超时均继续下一档。
#define WANTED_VOLTAGE 20U
#define BSP_PD_FALLBACK_VOLTAGE 9U
#define BSP_PD_DEFAULT_VOLTAGE 5U
// 每档实测确认使用独立于运行期保护的窗口，允许母线电容充放电。
#define BSP_PD_VOLTAGE_TOLERANCE_PERCENT 20U
#define BSP_PD_VOLTAGE_STABLE_MS 20U
#define BSP_PD_VOLTAGE_WAIT_MS 5000U

#if BSP_PD_DEFAULT_VOLTAGE != 5U || BSP_PD_FALLBACK_VOLTAGE <= BSP_PD_DEFAULT_VOLTAGE || \
    WANTED_VOLTAGE <= BSP_PD_FALLBACK_VOLTAGE || WANTED_VOLTAGE > 20U
#error "PD fixed voltage priorities must descend within SPR and end at 5 V"
#endif
#if BSP_PD_VOLTAGE_TOLERANCE_PERCENT >= 100U || BSP_PD_VOLTAGE_STABLE_MS == 0U || \
    BSP_PD_VOLTAGE_WAIT_MS <= BSP_PD_VOLTAGE_STABLE_MS
#error "PD voltage confirmation needs a valid tolerance and a bounded stability window"
#endif

// ============================================================================
// PD 受电端阻塞初始化，负责选择固定电压并确认母线已经稳定。
// ============================================================================
// 1. 配置 PA2/CC3、PA3/CC4，对应 Type-C 接口的 CC1、CC2。
// 2. 阻塞接收 Source_Capabilities，保存所有 PDO，仅选择 SPR 固定电压。
// 3. 依次申请 WANTED_VOLTAGE、BSP_PD_FALLBACK_VOLTAGE、BSP_PD_DEFAULT_VOLTAGE，默认20、9、5 V。
// 4. 每档等待 Accept、PS_RDY，再按宏确认电压稳定；5 V允许无PD合同但实测必须稳定。
// 5. 锁定选定电压，返回后仅由 PD 中断维护协议，不主动切换到其他电压。
// 必须在 BrickDefender 返回、1 ms 时基及电压 ADC 启动后调用一次，全局中断必须开启。
// PA2/PA3 与 SWCLK/SWDIO 共用；接入 Type-C 运行 PD 前，必须物理断开调试器的两根信号线。
// 每档均有超时；最终5 V也未确认时仍返回并打印原因，BSP_GetPDStartupReady为0，禁止栅极使能。
// 使用 USBPD1 内置缓冲搬运，不占 DMA1 通道；无 PPS/EPR、角色交换或运行期间重新选档接口。
void BSP_PD_Init_Block(void);

// ============================================================================
// PD 目标电压读取，负责返回上电流程实际锁定的固定档位，单位 mV。
// ============================================================================
// 初始化返回前为0，返回后为最终选定档位；全部失败时仍选择5 V作为保护目标。
// 返回值是目标配置，实测母线电压应当使用 BSP_GetSourceVoltage_mV 读取。
uint32_t BSP_GetPDTargetVoltage_mV(void);

// ============================================================================
// PD上电确认状态读取，负责向栅极使能提供本次启动的实测确认结果。
// ============================================================================
// 1表示上电时已确认目标档位稳定，0表示尚未完成或全部档位失败；运行期故障由电压看门狗锁存。
// 仅上电入口更新，后台协议不会解除启动失败状态，不因后续报文自动打开栅极。
uint8_t BSP_GetPDStartupReady(void);

#endif // BSP_PD_H
