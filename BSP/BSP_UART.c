#include "BSP_UART.h"
#include "ch32m030.h"

// ============================================================================
// 串口单字节提交，负责等待发送数据寄存器空闲后写入一字节。
// ============================================================================
// 仅由本模块的阻塞发送函数调用，不等待最后一位发送完成。
static void writeByte(uint8_t data)
{
    while((USART1->STATR & UART_STATR_TXE) == 0U)
    {
    }
    USART1->DATAR = data;
}

// ============================================================================
// 日志串口初始化，负责配置本板 PB1 上的 USART1 发送通路。
// ============================================================================
// 1. 使能并复位串口，配置 PB1 的复用映射。
// 2. 设置波特率和 8N1 帧格式，仅使能发送。
// 3. 准备 DMA1 通道 6，保持 DMA 通道及 UART DMA 请求关闭。
void BSP_UART_Init(void)
{
    // 1. 使能并复位串口，配置 PB1 的复用映射。
    RCC->PB2PCENR |= RCC_IOPBEN | RCC_AFIOEN | RCC_UART1EN;
    (void)RCC->PB2PCENR;
    RCC->PB2PRSTR |= RCC_UART1RST;
    RCC->PB2PRSTR &= ~RCC_UART1RST;
    // 重映射 3 仅修改 UART 字段，保留晶振及调试接口配置。
    AFIO->PCFR1 = (AFIO->PCFR1 & ~AFIO_PCFR1_UART1_REMAP) |
                  AFIO_PCFR1_UART1_REMAP_0 | AFIO_PCFR1_UART1_REMAP_1;
    GPIOB->BSHR = GPIO_Pin_1;
    GPIOB->CFGLR = (GPIOB->CFGLR & ~(GPIO_CFGLR_MODE1 | GPIO_CFGLR_CNF1)) |
                   GPIO_CFGLR_MODE1 | GPIO_CFGLR_CNF1_1;

    // 2. 设置波特率和 8N1 帧格式，仅使能发送。
    USART1->CTLR1 = 0U;
    USART1->CTLR2 = 0U;
    USART1->CTLR3 = 0U;
    // UART 使用 HCLK；BRR 为 HCLK/波特率四舍五入，包含整数和小数分频位。
    USART1->BRR = (uint16_t)((SystemCoreClock + BSP_UART_BAUD_RATE / 2U) /
                             BSP_UART_BAUD_RATE);
    USART1->CTLR1 = UART_CTLR1_UE | UART_CTLR1_TE;

    // 3. 准备 DMA1 通道 6，保持 DMA 通道及 UART DMA 请求关闭。
    RCC->HBPCENR |= RCC_DMA1EN;
    (void)RCC->HBPCENR;
    DMA1_Channel6->CFGR = 0U;
    DMA1->INTFCR = DMA_CGIF6;
    DMA1_Channel6->PADDR = (uint32_t)&USART1->DATAR;
    DMA1_Channel6->MADDR = 0U;
    DMA1_Channel6->CNTR = 0U;
    // 内存递增、外设地址固定、双端字节宽度、普通模式，无中断。
    // 整体赋值使 PL=00，固定最低优先级，仲裁时让位给电流采样的通道 2。
    DMA1_Channel6->CFGR = DMA_CFG6_DIR | DMA_CFG6_MINC;
}

// ============================================================================
// 串口发送完成状态读取，负责返回硬件 TC 标志。
// ============================================================================
// 仅读取硬件状态，不维护额外的发送状态副本。
uint8_t BSP_GetUARTTransmitComplete(void)
{
    return (uint8_t)((USART1->STATR & UART_STATR_TC) != 0U);
}

// ============================================================================
// 串口 DMA 提交，负责借用指定区间并启动一次发送。
// ============================================================================
// 1. 检查上一笔发送，忙时直接返回 0。
// 2. 设置源地址和字节数，使能 DMA 通道及 UART DMA 请求，返回 1。
uint8_t BSP_UARTTransmit_DMA(const uint8_t *data, uint16_t length)
{
    // 1. 检查上一笔发送，忙时直接返回 0。
    if((DMA1_Channel6->CFGR & DMA_CFG6_EN) != 0U ||
       BSP_GetUARTTransmitComplete() == 0U)
    {
        return 0U;
    }

    // 2. 设置源地址和字节数，使能 DMA 通道及 UART DMA 请求，返回 1。
    USART1->CTLR3 &= ~UART_CTLR3_DMAT;
    DMA1->INTFCR = DMA_CGIF6;
    DMA1_Channel6->MADDR = (uint32_t)data;
    DMA1_Channel6->CNTR = length;
    // 提交前保证先前的缓冲写入已经对 DMA 可见，同时约束编译器访存顺序。
    __asm volatile("fence rw, rw" ::: "memory");
    DMA1_Channel6->CFGR |= DMA_CFG6_EN;
    USART1->CTLR3 |= UART_CTLR3_DMAT;
    return 1U;
}

// ============================================================================
// 串口 DMA 完成检查，负责在主循环中回收完成或出错的发送。
// ============================================================================
// 1. 出错时停止 DMA 并归还数据，返回 ERROR。
// 2. 正常发送时等待 DMA 完成及串口 TC，再停止 DMA 并返回 READY。
// 所有等待均为状态检查，尚未完成时直接返回 BUSY，不阻塞主循环。
uint8_t BSP_UARTPoll_DMA(void)
{
    // 1. 出错时停止 DMA 并归还数据，返回 ERROR。
    const uint32_t flags = DMA1->INTFR;
    if((flags & DMA_TEIF6) != 0U)
    {
        USART1->CTLR3 &= ~UART_CTLR3_DMAT;
        DMA1_Channel6->CFGR &= ~DMA_CFG6_EN;
        DMA1->INTFCR = DMA_CGIF6;
        return BSP_UART_DMA_ERROR;
    }

    // 2. 正常发送时等待 DMA 完成及串口 TC，再停止 DMA 并返回 READY。
    if((flags & DMA_TCIF6) != 0U)
    {
        if(BSP_GetUARTTransmitComplete() == 0U) return BSP_UART_DMA_BUSY;
        USART1->CTLR3 &= ~UART_CTLR3_DMAT;
        DMA1_Channel6->CFGR &= ~DMA_CFG6_EN;
        DMA1->INTFCR = DMA_CGIF6;
        return BSP_UART_DMA_READY;
    }
    if((DMA1_Channel6->CFGR & DMA_CFG6_EN) != 0U) return BSP_UART_DMA_BUSY;
    return BSP_UART_DMA_READY;
}

// ============================================================================
// 终止异常串口接管，负责停止日志 DMA，允许直接阻塞打印异常现场。
// ============================================================================
// 1. 检查串口时钟及发送器使能，未准备好时不尝试初始化。
// 2. 关闭串口 DMA 请求及通道 6，清除 DMA 标志；不访问可能正被主循环修改的日志对象。
// 仅供不会返回主循环的终止异常调用，正常日志状态不再恢复。
uint8_t BSP_UARTBeginFaultOutput(void)
{
    // 1. 先查时钟，再访问串口寄存器，避免早期异常再次访问未准备好的外设。
    if((RCC->PB2PCENR & RCC_UART1EN) == 0U ||
       (USART1->CTLR1 & (UART_CTLR1_UE | UART_CTLR1_TE)) != (UART_CTLR1_UE | UART_CTLR1_TE))
        return 0U;

    // 2. 先停止外设请求，再停 DMA；只操作日志独占的通道 6。
    USART1->CTLR3 &= (uint16_t)~UART_CTLR3_DMAT;
    if((RCC->HBPCENR & RCC_DMA1EN) != 0U)
    {
        DMA1_Channel6->CFGR &= ~DMA_CFG6_EN;
        (void)DMA1_Channel6->CFGR;
        DMA1->INTFCR = DMA_CGIF6;
    }
    __asm volatile("fence rw, rw" ::: "memory");
    return 1U;
}

// ============================================================================
// 串口阻塞发送，负责提交指定字节并等待整个数据流发送完成。
// ============================================================================
// 1. 分发给 writeByte 逐字节提交。
// 2. 等待硬件 TC，确认最后一字节已经发完，再归还源数据。
void BSP_UARTTransmit_Block(const uint8_t *data, uint16_t length)
{
    if(length == 0U) return;

    // 1. 分发给 writeByte 逐字节提交。
    for(uint16_t index = 0U; index < length; ++index)
    {
        writeByte(data[index]);
    }

    // 2. 等待硬件 TC，确认最后一字节已经发完，再归还源数据。
    while(BSP_GetUARTTransmitComplete() == 0U)
    {
    }
}

// ============================================================================
// 串口阻塞日志输出，负责发送字符串并等待整条日志发送完成。
// ============================================================================
// 1. 分发给 writeByte 提交每个非零字符。
// 2. 等待硬件 TC，确认日志发送完成后归还字符串。
void BSP_UARTLog_Block(const char *text)
{
    // 1. 分发给 writeByte 提交每个非零字符。
    while(*text != '\0')
    {
        writeByte((uint8_t)*text);
        ++text;
    }

    // 2. 等待硬件 TC，确认日志发送完成后归还字符串。
    while(BSP_GetUARTTransmitComplete() == 0U)
    {
    }
}
