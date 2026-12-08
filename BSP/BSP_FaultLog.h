#ifndef BSP_FAULTLOG_H
#define BSP_FAULTLOG_H

#include <stdint.h>

// 本模块持有 HardFault 现场；保存完成后置 captured，直至复位不再改写。
typedef struct
{
    // 异常原因寄存器原值，供串口日志及调试器定位异常类别。
    uint32_t mcause;
    // 异常发生时的程序地址。
    uint32_t mepc;
    // 异常附加信息，可能为访问地址或非法指令，含义取决于 mcause。
    uint32_t mtval;
    // 停止中断之前的 mstatus 原值。
    uint32_t mstatus;
    // 全部寄存器已保存时置 1，串口输出前发布。
    uint8_t captured;
} HardFaultSnapshot;

extern volatile HardFaultSnapshot g_HardFaultSnapshot;

// ============================================================================
// 终止异常日志，负责保存异常寄存器、接管串口阻塞打印并永久停住。
// ============================================================================
// 调用方必须先执行 BSP_GateDriver_Brake；本函数随后关闭中断，不会返回或自动复位。
// 串口未初始化时仅保存现场并停住；不依赖普通日志缓冲、DMA 或 SysTick。
// 禁止内联，保证串口处理的栈帧不会被移动到异常入口刹车之前。
void BSP_FaultLogAndHalt(void) __attribute__((noreturn, noinline));

#endif // BSP_FAULTLOG_H
