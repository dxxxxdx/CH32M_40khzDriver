#ifndef BSP_SOURCEVOLTAGEDETECT_H
#define BSP_SOURCEVOLTAGEDETECT_H

#include "ch32m030.h"

// 本板 ADC 参考电压使用 VDD33 标称值；需要修正测量比例时修改此编译期常量。
#define BSP_SOURCE_VOLTAGE_REFERENCE_MV 3300U
// R10 = 47 kΩ、R9 = 4.7 kΩ，PB4 电压为电源电压的 1/11。
#define BSP_SOURCE_VOLTAGE_DIVIDER 11U
#define BSP_SOURCE_VOLTAGE_ADC_MAX 4095U
// 相对本次PD最终选定档位的过压、欠压允许偏差，分别配置，默认均为25%。
// 20 V档默认保护窗口15～25 V；9 V档6.75～11.25 V；5 V档3.75～6.25 V。
#define BSP_SOURCE_VOLTAGE_OVERVOLTAGE_PERCENT 25U
#define BSP_SOURCE_VOLTAGE_UNDERVOLTAGE_PERCENT 25U
// 未捕获有效故障电压时的返回值；0 mV 本身可能是有效的欠压读数。
#define BSP_SOURCE_VOLTAGE_INVALID_MV UINT32_MAX

#if BSP_SOURCE_VOLTAGE_UNDERVOLTAGE_PERCENT >= 100U || BSP_SOURCE_VOLTAGE_OVERVOLTAGE_PERCENT > 100U
#error "Source voltage watchdog tolerances must define a positive, bounded window"
#endif

// ============================================================================
// 电源电压检测初始化，负责配置 PB4/ADC IN17 并完成 ADC 自校准。
// ============================================================================
// 1. 将 PB4 设为模拟输入及 VHV 分压监测模式，不选择过压复位模式。
// 2. 配置 ADC1 规则组单通道、单次软件触发、右对齐和 59.5 周期采样。
// 3. 等待 ADC 上电稳定，复位并执行自校准。
// 仅在上电、系统时钟稳定后调用；本接口配置 ADC1，不与其他 ADC 初始化并行使用。
// 用户选择字 OV_CFG 必须为 1，允许 PWR 选择 PB4 功能；本模块不写 Flash 选择字。
static inline void BSP_SourceVoltageDetect_Init(void)
{
    // 1. 将 PB4 设为模拟输入及 VHV 分压监测模式，不选择过压复位模式。
    RCC->PB2PCENR |= RCC_IOPBEN | RCC_ADC1EN;
    RCC->PB1PCENR |= RCC_PWREN;
    (void)RCC->PB2PCENR;
    (void)RCC->PB1PCENR;
    GPIOB->CFGLR &= ~(GPIO_CFGLR_MODE4 | GPIO_CFGLR_CNF4);
    PWR->CTLR = (PWR->CTLR & ~PWR_CTLR_SEL_IO_VHV) | PWR_CTLR_SEL_IO_VHV_1;

    // 2. 配置 ADC1 规则组单通道、单次软件触发、右对齐和 59.5 周期采样。
    // 当前 HCLK 为 72 MHz，8 分频得到 9 MHz ADC 时钟。
    RCC->CFGR0 = (RCC->CFGR0 & ~RCC_ADCPRE) | RCC_ADCPRE_DIV8;
    RCC->PB2PRSTR |= RCC_ADC1RST;
    RCC->PB2PRSTR &= ~RCC_ADC1RST;
    ADC1->CTLR1 = 0U;
    ADC1->CTLR2 = 0U;
    ADC1->CTLR3 = 0U;
    ADC1->RSQR1 = 0U;
    ADC1->RSQR2 = 0U;
    ADC1->RSQR3 = ADC_Channel_17;
    ADC1->SAMPTR1 = ADC_SMP17;
    ADC1->CTLR2 = ADC_ADON;

    // 3. 等待 ADC 上电稳定，复位并执行自校准。
    // 每次循环至少执行一个 CPU 周期的 NOP，按 HCLK 留出至少 10 us，覆盖 7 us 稳定时间。
    for(uint32_t cycle = 0U; cycle < SystemCoreClock / 100000U; ++cycle)
    {
        __NOP();
    }
    ADC1->CTLR2 |= ADC_RSTCAL;
    while((ADC1->CTLR2 & ADC_RSTCAL) != 0U)
    {
    }
    ADC1->CTLR2 |= ADC_CAL;
    while((ADC1->CTLR2 & ADC_CAL) != 0U)
    {
    }
    // 读取并丢弃校准码，清除校准阶段留下的状态。
    (void)ADC1->RDATAR;
    ADC1->STATR = 0U;
}

// ============================================================================
// 电源电压看门狗初始化，负责按PD最终目标及独立的过压、欠压偏差配置连续保护。
// ============================================================================
// 必须先完成电压ADC初始化和BSP_PD_Init_Block；全部档位失败时仍按5 V目标保护，栅极保持关闭。
// 仅监视 IN17 原始转换值；越界产生中断，不启用 ADC 看门狗复位。
// 越界后锁存故障并停止重复的看门狗中断，ADC 继续转换；仅上电初始化时清除故障。
// 后续 PWM 初始化必须配置安全关断电平、关闭 AOE，输出使能前必须检查故障状态。
void BSP_SourceVoltageWatchdog_Init(void);

// ============================================================================
// 电源电压故障读取，负责返回看门狗中断锁存的越界状态。
// ============================================================================
// 返回0表示尚未越界，返回1表示曾超出配置窗口；读取不会清除故障。
uint8_t BSP_GetSourceVoltageFault(void);

// ============================================================================
// 电源故障电压读取，负责返回首次保护中断捕获的越界电压，单位 mV。
// ============================================================================
// 返回值取自中断入口的原始读数，后续母线恢复不会覆盖；读取不触发 ADC 转换。
// 尚未发生故障，或中断入口读数已恢复到窗口内时，返回 BSP_SOURCE_VOLTAGE_INVALID_MV。
uint32_t BSP_GetSourceVoltageFault_mV(void);

// ============================================================================
// 电源电压原始码换算，负责按本板参考电压与分压比换算成整数毫伏。
// ============================================================================
// 输入必须是已经取得的 12 位 ADC 原始码；实时电压及故障快照共用同一换算规则。
static inline uint32_t BSP_SourceVoltageRawTo_mV(uint32_t raw)
{
    // 最大中间值为 4095 × 3300 × 11 + 2047，可由 uint32_t 容纳。
    return (raw * BSP_SOURCE_VOLTAGE_REFERENCE_MV * BSP_SOURCE_VOLTAGE_DIVIDER +
            BSP_SOURCE_VOLTAGE_ADC_MAX / 2U) / BSP_SOURCE_VOLTAGE_ADC_MAX;
}

// ============================================================================
// 电源电压读取，负责完成一次 IN17 采样并返回母线电压，单位 mV。
// ============================================================================
// 1. 看门狗启动前软件触发一次转换，启动后等待下一次连续转换，再读取 12 位结果。
// 2. 按 VDD33 标称参考电压及 11 倍分压比例换算，四舍五入到整数毫伏。
// 必须先完成初始化；仅在主循环串行调用，ADC1 规则组必须保持为单通道 IN17。
// 返回值直接来自本次采样，不维护缓存、不依赖 Service；精度受实际 VDD33 和分压电阻影响。
static inline uint32_t BSP_GetSourceVoltage_mV(void)
{
    // 1. 仅清 EOC，保留可能同时到达的看门狗标志，避免读取电压时吞掉保护中断。
    ADC1->STATR = ~(uint32_t)ADC_EOC;
    if((ADC1->CTLR2 & ADC_CONT) == 0U)
        ADC1->CTLR2 |= ADC_EXTTRIG | ADC_SWSTART;
    while((ADC1->STATR & ADC_EOC) == 0U)
    {
    }
    const uint32_t raw = ADC1->RDATAR & BSP_SOURCE_VOLTAGE_ADC_MAX;

    // 2. 按 VDD33 标称参考电压及 11 倍分压比例换算，四舍五入到整数毫伏。
    return BSP_SourceVoltageRawTo_mV(raw);
}

#endif // BSP_SOURCEVOLTAGEDETECT_H
