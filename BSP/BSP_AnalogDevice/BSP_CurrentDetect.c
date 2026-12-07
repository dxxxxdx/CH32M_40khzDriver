//
// Created by dxxdx on 2026/12/7.
//

#include "BSP_CurrentDetect.h"
#include "BSP_OPA.h"
#include "BSP_SourceVoltageDetect.h"
#include "BSP_Clock.h"
#include "BSP_GateDriver.h"
#include "log_ch32.h"

#define CURRENT_FILTER_FRACTION 256U
#define CURRENT_PROBE_TIMEOUT_MS 2U

// 本模块持有电流零点、独立滤波状态和故障快照，全部静态分配。
typedef struct
{
    // ADC 中断更新的绝对 ADC 均值，保留 8 位小数；SysTick 和主循环只读。
    volatile int32_t averageRawQ8;
    // SysTick 首次过流时写入的平均电流，0 表示尚未故障。
    volatile uint32_t fault_mA;
    // ADC 中断累计完成的定时采样次数，主循环负责读取并判断采样链路是否运行。
    volatile uint32_t sampleCount;
    // 根据运放标称偏置换算的零点，不使用上电时可能已有电流的读数。
    volatile uint16_t zeroRaw;
    // ADC 中断更新的最近一次 ADC9 原始码，首个定时样本到达前为 0。
    volatile uint16_t latestRaw;
    // 首个定时注入样本更新完成后置 1，阻止启动阶段使用尚未采样的读数。
    volatile uint8_t ready;
} CurrentDetectState;

static CurrentDetectState currentDetect;

// ============================================================================
// 注入通路自检，负责在 JEOC 中断关闭时软件触发一次 ADC9 并记录转换结果。
// ============================================================================
// 1. 使用已配置的 JSWSTART 触发源，在 2 ms 内等待转换完成。
// 2. 记录原始结果或超时状态，清除注入标志；不参与零点、均值或定时样本计数。
// 仅由初始化调用；1 ms 时基必须已运行，不暂停 IN17 规则组或电压看门狗。
static void probeInjectedConversion(void)
{
    // 1. 使用已配置的 JSWSTART 触发源，在 2 ms 内等待转换完成。
    ADC1->STATR = ~(uint32_t)(ADC_JEOC | ADC_JSTRT);
    const uint32_t start_ms = BSP_GetTick1ms();
    ADC1->CTLR2 |= ADC_JEXTTRIG | ADC_JSWSTART;
    while((ADC1->STATR & ADC_JEOC) == 0U &&
          (uint32_t)(BSP_GetTick1ms() - start_ms) < CURRENT_PROBE_TIMEOUT_MS)
    {
    }

    // 2. 仅记录自检结果，不将本次软件转换计为定时样本。
    if((ADC1->STATR & ADC_JEOC) != 0U)
    {
        const uint32_t raw = ADC1->IDATAR1 & BSP_SOURCE_VOLTAGE_ADC_MAX;
        LOG("[CURRENT] SW probe raw=");
        LOG_U32(raw);
    }
    else
    {
        LOG("[CURRENT] SW probe timeout STATR=");
        LOG_HEX32(ADC1->STATR);
    }
    LOG_NL();
    ADC1->CTLR2 &= ~(ADC_JSWSTART | ADC_JEXTTRIG);
    ADC1->STATR = ~(uint32_t)(ADC_JEOC | ADC_JSTRT);
}

// ============================================================================
// 电流检测初始化，负责建立 ADC9 注入通路、设置标称零点并启动 500 us 采样。
// ============================================================================
// 1. 关闭桥臂，准备停止状态的 TIM3 及 ADC1 单通道注入序列，不复位共享 ADC。
// 2. 使用运放标称偏置初始化零点，清除样本计数；上电已有电流时也能正常测量。
// 3. 自检软件转换，配置 TIM3_CH1 内部 PWM2 触发，每次转换由共享 ADC 中断更新均值。
// 4. 等待首个定时样本，记录计数器、标志及使能寄存器，供主循环发送。
void BSP_CurrentDetect_Init(void)
{
    // 1. 关闭桥臂，准备停止状态的 TIM3 及 ADC1 单通道注入序列，不复位共享 ADC。
    currentDetect.ready = 0U;
    BSP_GateDriver_Brake();
    RCC->PB1PCENR |= RCC_TIM3EN;
    (void)RCC->PB1PCENR;
    RCC->PB1PRSTR |= RCC_TIM3RST;
    RCC->PB1PRSTR &= ~RCC_TIM3RST;
    TIM3->CTLR1 = 0U;
    TIM3->DMAINTENR = 0U;
    // 规则组、注入组均为单项序列；使用扫描模式承载规则转换中的触发注入。
    ADC1->CTLR1 = (ADC1->CTLR1 & ~(ADC_JEOCIE | ADC_JAUTO | ADC_JDISCEN)) | ADC_SCAN;
    ADC1->CTLR2 = (ADC1->CTLR2 & ~(ADC_JEXTSEL | ADC_JEXTTRIG)) | ADC_JEXTTRIG;
    // 单通道注入序列 JL=0 时，第一项必须填在 JSQ4；结果依然进入 IDATAR1。
    ADC1->ISQR = (uint32_t)ADC_Channel_9 << 15;
    ADC1->IOFR1 = 0U;
    // IN9 使用 59.5 周期采样，9 MHz ADC 时钟下一次转换约 8 us。
    ADC1->SAMPTR2 = (ADC1->SAMPTR2 & ~ADC_SMP9) | ADC_SMP9;

    // 2. 使用运放标称偏置初始化零点，清除样本计数；禁止把启动电流当作零点。
    currentDetect.zeroRaw = (uint16_t)((BSP_OPA_ISP1_BIAS_MV * BSP_SOURCE_VOLTAGE_ADC_MAX +
                                      BSP_SOURCE_VOLTAGE_REFERENCE_MV / 2U) /
                                     BSP_SOURCE_VOLTAGE_REFERENCE_MV);
    currentDetect.averageRawQ8 = (int32_t)currentDetect.zeroRaw * (int32_t)CURRENT_FILTER_FRACTION;
    currentDetect.fault_mA = 0U;
    currentDetect.sampleCount = 0U;
    currentDetect.latestRaw = 0U;

    // 3. 先独立验证 ADC9 转换，再建立定时器到 ADC 的周期触发通路。
    probeInjectedConversion();
    // TIM3 使用 HB 时钟；72 MHz 下 PSC=71、ATRLR=499，每 500 us 产生一次比较事件。
    TIM3->SMCFGR = 0U;
    TIM3->PSC = (uint16_t)(SystemCoreClock / 1000000U - 1U);
    TIM3->ATRLR = BSP_CURRENT_SAMPLE_PERIOD_US - 1U;
    TIM3->CH1CVR = BSP_CURRENT_SAMPLE_PERIOD_US / 2U;
    // OC1M=111：内部 PWM2，在 CNT=250 时产生上升沿，每个周期都能重新触发。
    // 相比冻结模式，同时保证比较匹配和内部参考信号的周期边沿。
    TIM3->CHCTLR1 = TIM_OC1M;
    TIM3->CCER = TIM_CC1E;
    TIM3->SWEVGR = TIM_UG;
    TIM3->INTFR = 0U;
    // 不配置 GPIO 复用输出，不启用 TIM3 中断或 DMA，仅使用内部 CC1 事件。
    ADC1->CTLR2 = (ADC1->CTLR2 & ~ADC_JEXTSEL) |
                  ADC_ExternalTrigInjecConv_T3_CC1 | ADC_JEXTTRIG;
    ADC1->STATR = ~(uint32_t)(ADC_JEOC | ADC_JSTRT);
    ADC1->CTLR1 |= ADC_JEOCIE;
    TIM3->CTLR1 |= TIM_CEN;

    // 4. 在 2 ms 内检查至少一次硬件触发、中断及均值更新，不以软件样本冒充成功。
    const uint32_t timerStart_ms = BSP_GetTick1ms();
    while(currentDetect.sampleCount == 0U &&
          (uint32_t)(BSP_GetTick1ms() - timerStart_ms) < CURRENT_PROBE_TIMEOUT_MS)
    {
    }
    const uint32_t timerSamples = currentDetect.sampleCount;
    const uint16_t timerCount = TIM3->CNT;
    const uint16_t timerFlags = TIM3->INTFR;
    const uint32_t adcFlags = ADC1->STATR;
    LOG("[CURRENT] TIM3 probe samples=");
    LOG_U32(timerSamples);
    LOG(" CNT=");
    LOG_U32(timerCount);
    LOG(" INTFR=");
    LOG_HEX16(timerFlags);
    LOG(" ADC_STATR=");
    LOG_HEX32(adcFlags);
    LOG(" IRQ_en=");
    LOG_U32(NVIC_GetStatusIRQ(ADC_IRQn));
    LOG(" IRQ_pending=");
    LOG_U32(NVIC_GetPendingIRQ(ADC_IRQn));
    LOG_NL();

    LOG("[CURRENT] nominal zero ADC=");
    LOG_U32(currentDetect.zeroRaw);
    LOG(" period=");
    LOG_U32(BSP_CURRENT_SAMPLE_PERIOD_US);
    LOG("us filter K=");
    LOG_U32(BSP_CURRENT_FILTER_WINDOW);
    LOG_NL();
    LOG("[CURRENT] OPA_clk=");
    LOG_U32((RCC->HBPCENR & RCC_OPAEN) != 0U);
    LOG(" TIM3_clk=");
    LOG_U32((RCC->PB1PCENR & RCC_TIM3EN) != 0U);
    LOG(" ADC_clk=");
    LOG_U32((RCC->PB2PCENR & RCC_ADC1EN) != 0U);
    LOG(" ISP_CTLR=");
    LOG_HEX32(OPA->ISP_CTLR);
    LOG_NL();
    LOG("[CURRENT] TIM3_CTLR1=");
    LOG_HEX32(TIM3->CTLR1);
    LOG(" CHCTLR1=");
    LOG_HEX16(TIM3->CHCTLR1);
    LOG(" ADC_CTLR1=");
    LOG_HEX32(ADC1->CTLR1);
    LOG(" ADC_CTLR2=");
    LOG_HEX32(ADC1->CTLR2);
    LOG(" ISQR=");
    LOG_HEX32(ADC1->ISQR);
    LOG_NL();
}

// ============================================================================
// 电流均值读取，负责扣除零点并按 ADC 参考、运放增益和采样电阻换算为 mA。
// ============================================================================
// 仅读取一次 32 位均值快照，允许由 SysTick 抢占 ADC 中断后读取上一份完整均值。
uint32_t BSP_GetCurrentAverage_mA(void)
{
    if(currentDetect.ready == 0U) return 0U;
    const int32_t deltaQ8 = currentDetect.averageRawQ8 -
                           (int32_t)currentDetect.zeroRaw * (int32_t)CURRENT_FILTER_FRACTION;
    if(deltaQ8 <= 0) return 0U;
    const uint32_t deltaRaw = ((uint32_t)deltaQ8 + CURRENT_FILTER_FRACTION / 2U) /
                             CURRENT_FILTER_FRACTION;
    // 原式为 deltaRaw*Vref_mV*1000/(4095*增益*电阻_mΩ)。分子分母约去 5，避免 32 位溢出。
    const uint32_t scale = (BSP_SOURCE_VOLTAGE_ADC_MAX / 5U) *
                           BSP_OPA_ISP1_GAIN * BSP_CURRENT_SHUNT_MOHM;
    return (deltaRaw * BSP_SOURCE_VOLTAGE_REFERENCE_MV * 200U + scale / 2U) / scale;
}

// ============================================================================
// 电流故障读取，负责返回首次超限时保存的平均电流。
// ============================================================================
uint32_t BSP_GetCurrentFault_mA(void)
{
    return currentDetect.fault_mA;
}

// ============================================================================
// 电流原始码读取，负责返回中断最近一次接收的 ADC9 原始结果，不扣零点。
// ============================================================================
uint16_t BSP_GetCurrentRaw(void)
{
    return currentDetect.latestRaw;
}

// ============================================================================
// 电流零点读取，负责返回换算时扣除的标称零点，供主循环诊断。
// ============================================================================
uint16_t BSP_GetCurrentZeroRaw(void)
{
    return currentDetect.zeroRaw;
}

// ============================================================================
// 电流采样计数读取，负责返回共享 ADC 中断实际处理的累计定时样本数。
// ============================================================================
uint32_t BSP_GetCurrentSampleCount(void)
{
    return currentDetect.sampleCount;
}

// ============================================================================
// 电流采样中断分发，负责读取一次注入结果并更新 Q8 精度的递推均值。
// ============================================================================
// 1. 仅处理已使能的 JEOC，读取原始码并清除注入标志。
// 2. 首个样本直接建立均值，后续按 K=8 递推；更新诊断数据并发布 ready。
// 不改写规则组配置，不换算毫安、不打印日志。
void BSP_CurrentDetect_HandleADC(void)
{
    // 1. 仅处理已使能的 JEOC，读取原始码并清除注入标志。
    if((ADC1->STATR & ADC_JEOC) == 0U || (ADC1->CTLR1 & ADC_JEOCIE) == 0U) return;
    const uint32_t raw = ADC1->IDATAR1 & BSP_SOURCE_VOLTAGE_ADC_MAX;
    ADC1->STATR = ~(uint32_t)(ADC_JEOC | ADC_JSTRT);
    // 2. 首个样本直接建立均值，避免启动时已有电流仍从零点缓慢爬升。
    const int32_t rawQ8 = (int32_t)(raw * CURRENT_FILTER_FRACTION);
    const int32_t previous = currentDetect.averageRawQ8;
    currentDetect.averageRawQ8 = (currentDetect.ready == 0U) ? rawQ8 :
        previous + (rawQ8 - previous) / (int32_t)BSP_CURRENT_FILTER_WINDOW;
    currentDetect.latestRaw = (uint16_t)raw;
    ++currentDetect.sampleCount;
    currentDetect.ready = 1U;
}

// ============================================================================
// 电流故障停机，负责立即刹车并仅保存第一次超限的电流快照。
// ============================================================================
void BSP_CurrentDetect_Trip(uint32_t current_mA)
{
    BSP_GateDriver_Brake();
    if(currentDetect.fault_mA == 0U) currentDetect.fault_mA = current_mA;
}
