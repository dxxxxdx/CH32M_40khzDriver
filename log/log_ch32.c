#include "log_ch32.h"
#include "BSP_UART.h"

// 本板唯一日志缓冲，静态零初始化，仅由 g_Log 引用并按区间借用给 DMA。
static LogBuffer logBuffer;

// ============================================================================
// 本板发送完成检查，负责将 BSP 的 DMA 状态转换为日志组件状态。
// ============================================================================
// 分发给 BSP_UARTPoll_DMA 回收已完成或出错的 DMA，不启动下一次发送。
static uint8_t pollTransmit(void)
{
    const uint8_t state = BSP_UARTPoll_DMA();
    if(state == BSP_UART_DMA_BUSY) return LOG_TRANSMIT_BUSY;
    if(state == BSP_UART_DMA_ERROR) return LOG_TRANSMIT_ERROR;
    return LOG_TRANSMIT_READY;
}

Log g_Log =
{
    .buffer = &logBuffer,
    .transmit = BSP_UARTTransmit_DMA,
    .pollTransmit = pollTransmit,
};
