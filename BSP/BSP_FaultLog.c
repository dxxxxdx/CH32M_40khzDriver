//
// Created by dxxdx on 2026/12/8.
//

#include "BSP_FaultLog.h"
#include "BSP_UART.h"
#include "ch32m030.h"

// ============================================================================
// 异常十六进制输出，负责将一个 32 位现场值阻塞打印为 0x 加八位大写 HEX。
// ============================================================================
// 仅由已接管串口的 BSP_FaultLogAndHalt 调用，不使用 printf 或正常日志缓冲。
static void faultWriteHex32(uint32_t value)
{
    static const uint8_t digits[] = "0123456789ABCDEF";
    uint8_t text[10];
    text[0] = '0';
    text[1] = 'x';
    for(uint32_t index = 0U; index < 8U; ++index)
        text[index + 2U] = digits[(value >> ((7U - index) * 4U)) & 0xFU];
    BSP_UARTTransmit_Block(text, (uint16_t)sizeof(text));
}

// ============================================================================
// HardFault 现场处理，负责在入口已刹车后保存寄存器、打印日志并永久停住。
// ============================================================================
// 保持独立且不内联，避免串口打印所需的栈帧被移动到入口刹车之前。
void BSP_FaultLogAndHalt(void)
{
    // 1. 从标准 CSR 读取状态，随后按 WCH 的中断镜像写法停止中断，保留原始状态用于打印。
    uint32_t value;
    __asm volatile("csrr %0, mstatus\n\tcsrc 0x800, %1\n\tfence.i"
                   : "=&r"(value) : "r"(0x88U) : "memory");
    g_HardFaultSnapshot.mstatus = value;
    __asm volatile("csrr %0, mcause" : "=r"(value));
    g_HardFaultSnapshot.mcause = value;
    __asm volatile("csrr %0, mepc" : "=r"(value));
    g_HardFaultSnapshot.mepc = value;
    __asm volatile("csrr %0, mtval" : "=r"(value));
    g_HardFaultSnapshot.mtval = value;
    g_HardFaultSnapshot.captured = 1U;

    // 2. 停止在途日志 DMA 后直接阻塞发送，避免与主循环中的环形日志状态重入。
    if(BSP_UARTBeginFaultOutput() != 0U)
    {
        BSP_UARTLog_Block("\r\n[HARDFAULT] PWM stopped\r\n[HARDFAULT] mcause=");
        faultWriteHex32(g_HardFaultSnapshot.mcause);
        BSP_UARTLog_Block(" mepc=");
        faultWriteHex32(g_HardFaultSnapshot.mepc);
        BSP_UARTLog_Block(" mtval=");
        faultWriteHex32(g_HardFaultSnapshot.mtval);
        BSP_UARTLog_Block(" mstatus=");
        faultWriteHex32(g_HardFaultSnapshot.mstatus);
        BSP_UARTLog_Block("\r\n[HARDFAULT] halted, reset required\r\n");
    }

    // 3. 不返回异常指令、不自动复位，防止故障后反复启动输出。
    while(1)
    {
        __NOP();
    }
}

// 本模块唯一的异常快照，HardFault 写入，串口打印及调试器只读；复位时由启动代码清零。
volatile HardFaultSnapshot g_HardFaultSnapshot = {0};
