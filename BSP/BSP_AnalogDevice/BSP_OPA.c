#include "BSP_OPA.h"
#include "ch32m030.h"

// 仅覆盖 ISP1 的配置位，保留 ISP2 及保留位的原有值。
#define BSP_OPA_ISP1_CONFIG_MASK (ISP_CTLR_ISP1_EN | ISP_CTLR_ISP1_GAIN | \
    ISP_CTLR_ISP1_VFBIAS | ISP_CTLR_ISP1_NSEL | ISP_CTLR_ISP1_SEL_IO | \
    ISP_CTLR_ISP1_QDET1_EN | ISP_CTLR_ISP1_QDET1_PD30K | ISP_CTLR_ISP1_QDET1_VBSEL)

// ============================================================================
// 电流采样运放初始化，负责建立 ISP1 到 OPA3 及 ADC9 内部节点的模拟通路。
// ============================================================================
// 1. 使能 OPA 和 GPIOA 时钟，将板上已接地的 PA8 保持为模拟输入。
// 2. 关闭 ISP1 后配置内部 VSS 负端、16 倍增益及 0.55 V 偏置，关闭 Q 检测支路。
// 3. 使能 OPA3，至少等待 10 us，让模拟通路稳定。
// 仅在上电、栅极输出启动前调用一次；不配置 ADC，不启动采样或执行零点校准。
void BSP_OPA_Init(void)
{
    // 1. 使能 OPA 和 GPIOA 时钟，将板上已接地的 PA8 保持为模拟输入。
    RCC->PB2PCENR |= RCC_IOPAEN;
    RCC->HBPCENR |= RCC_OPAEN;
    (void)RCC->PB2PCENR;
    (void)RCC->HBPCENR;
    // 本板 PA8 直接接地，必须保持输入；OPA3 负端实际使用内部 VSS。
    GPIOA->CFGHR &= ~(GPIO_CFGHR_MODE8 | GPIO_CFGHR_CNF8);

    // 2. 关闭 ISP1 后配置内部 VSS 负端、16 倍增益及 0.55 V 偏置，关闭 Q 检测支路。
    // GAIN=10：16 倍；VFBIAS=0：0.55 V；NSEL=1：VSS；SEL_IO=1：输出接 ADC9 节点。
    // QDET1_EN、QDET1_PD30K、QDET1_VBSEL 均为 0，断开 PA14 及 Q 检测参考、下拉。
    OPA->ISP_CTLR = (OPA->ISP_CTLR & ~BSP_OPA_ISP1_CONFIG_MASK) |
                   ((uint32_t)BSP_OPA_ISP1_GAIN_CODE << 1) | ISP_CTLR_ISP1_NSEL | ISP_CTLR_ISP1_SEL_IO;

    // 3. 使能 OPA3，至少等待 10 us，让模拟通路稳定。
    OPA->ISP_CTLR |= ISP_CTLR_ISP1_EN;
    // 数据手册给出的唤醒时间为 1 us；每次循环至少一个 NOP，按 HCLK 留出 10 us。
    for(uint32_t cycle = 0U; cycle < SystemCoreClock / 100000U; ++cycle)
    {
        __NOP();
    }
}
