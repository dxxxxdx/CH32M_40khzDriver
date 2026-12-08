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
#define CURRENT_DMA_START_TIMEOUT_MS 5U
#define CURRENT_DMA_SAMPLE_COUNT (BSP_CURRENT_DMA_BLOCK_SAMPLES * 2U)
#define CURRENT_ADC_TRIGGER_US (BSP_CURRENT_SAMPLE_PERIOD_US / 4U)
#define CURRENT_DMA_FETCH_US (BSP_CURRENT_SAMPLE_PERIOD_US * 3U / 4U)

// 9 MHz、59.5+12.5 周期转换约 8 us；两次比较之间必须覆盖转换及触发同步余量。
#if ((CURRENT_DMA_FETCH_US - CURRENT_ADC_TRIGGER_US) * (SystemCoreClock / 8U)) <= (74U * 1000000U)
#error "TIM3 DMA fetch must follow ADC9 conversion completion"
#endif

// 本模块持有电流零点、独立滤波状态和故障快照，全部静态分配。
typedef struct
{
    // DMA 中断每处理完一个半区发布的平均电流，单位 mA，已扣零点，保留零漂负值。
    volatile int32_t average_mA;

    // DMA 中断入口 ADC9 样本扣除标称零点后换算的瞬时 mA，未滤波，保留零漂负值。
    volatile int32_t instant_mA;

    // SysTick 首次过流时写入的平均电流，0 表示尚未故障。
    volatile int32_t fault_mA;
    // DMA 中断累计处理的样本数，每个成功半区增加 32，主循环只读。
    volatile uint32_t sampleCount;
    // 根据运放标称偏置换算的零点，不使用上电时可能已有电流的读数。
    volatile uint16_t zeroRaw;
    // DMA 中断更新的半区末尾 ADC9 原始码，首个半区到达前为 0。
    volatile uint16_t latestRaw;
    // 首个 DMA 半区更新完成后置 1，阻止启动阶段使用尚未采样的读数。
    volatile uint8_t ready;
    // 初始化或 DMA 中断维护的首次采样故障原因，非零时禁止重新使能全桥。
    volatile uint8_t samplingFault;
    // 仅供初始化及 DMA 中断维护的递推滤波内部状态，使用 ADC 原始码 Q8 保留精度。
    int32_t filterRawQ8;
    // 本模块持有的 128 字节双半区缓冲；DMA 写活动半区，中断仅读取已完成半区。
    volatile uint16_t dmaSamples[CURRENT_DMA_SAMPLE_COUNT] __attribute__((aligned(4)));
} CurrentDetectState;

static CurrentDetectState currentDetect;

void DMA1_Channel2_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));

// ============================================================================
// 采样故障停机，负责先刹车、锁存首次原因，再停止电流触发和 DMA。
// ============================================================================
// 仅由初始化或 DMA 中断调用；保留最近均值及 IN17 连续转换，不停止电压看门狗。
static void stopSampling(uint8_t fault)
{
    BSP_GateDriver_Brake();
    if(currentDetect.samplingFault == 0U) currentDetect.samplingFault = fault;
    TIM3->DMAINTENR = 0U;
    TIM3->CTLR1 &= (uint16_t)~TIM_CEN;
    ADC1->CTLR2 &= ~ADC_JEXTTRIG;
    DMA1_Channel2->CFGR &= ~(uint32_t)DMA_CFGR2_EN;
    (void)DMA1_Channel2->CFGR;
    DMA1->INTFCR = DMA_CGIF2;
}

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
// 电流检测初始化，负责建立 ADC9 注入及 DMA 通路，设置标称零点并启动 50 us 采样。
// ============================================================================
// 1. 关闭桥臂，准备停止状态的 TIM3、DMA1 通道 2 及 ADC1 注入序列。
// 2. 使用运放标称偏置初始化零点，清除样本计数；上电已有电流时也能正常测量。
// 3. 自检软件转换，CH1 触发 ADC、CH2 延后请求 DMA；半满及全满中断更新均值。
// 4. 等待首个 DMA 半区，失败时停止采样并锁存故障；记录寄存器供主循环发送。
void BSP_CurrentDetect_Init(void)
{
    // 1. 关闭桥臂，准备 TIM3 和通道 2；不复位共享 ADC 或整个 DMA 控制器。
    currentDetect.ready = 0U;
    BSP_GateDriver_Brake();
    RCC->PB1PCENR |= RCC_TIM3EN;
    (void)RCC->PB1PCENR;
    RCC->PB1PRSTR |= RCC_TIM3RST;
    RCC->PB1PRSTR &= ~RCC_TIM3RST;
    TIM3->CTLR1 = 0U;
    TIM3->DMAINTENR = 0U;
    RCC->HBPCENR |= RCC_DMA1EN;
    (void)RCC->HBPCENR;
    NVIC_DisableIRQ(DMA1_Channel2_IRQn);
    DMA1_Channel2->CFGR = 0U;
    (void)DMA1_Channel2->CFGR;
    DMA1->INTFCR = DMA_CGIF2;
    // 规则组、注入组均为单项序列；使用扫描模式承载规则转换中的触发注入。
    ADC1->CTLR1 = (ADC1->CTLR1 & ~(ADC_EOCIE | ADC_JEOCIE | ADC_JAUTO | ADC_JDISCEN)) | ADC_SCAN;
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
    currentDetect.filterRawQ8 = (int32_t)currentDetect.zeroRaw * (int32_t)CURRENT_FILTER_FRACTION;
    currentDetect.average_mA = 0;
    currentDetect.instant_mA = 0;
    currentDetect.fault_mA = 0;
    currentDetect.sampleCount = 0U;
    currentDetect.latestRaw = 0U;
    currentDetect.samplingFault = 0U;

    // 3. 先独立验证 ADC9 转换，再建立定时器到 ADC 的周期触发通路。
    probeInjectedConversion();
    // TIM3 使用 HB 时钟；72 MHz 下 PSC=71、ATRLR=49，每 50 us 触发一次 ADC9。
    TIM3->SMCFGR = 0U;
    TIM3->PSC = (uint16_t)(SystemCoreClock / 1000000U - 1U);
    TIM3->ATRLR = BSP_CURRENT_SAMPLE_PERIOD_US - 1U;
    TIM3->CH1CVR = CURRENT_ADC_TRIGGER_US;
    TIM3->CH2CVR = CURRENT_DMA_FETCH_US;
    // CH1 PWM2 在 CNT=12 时触发 ADC；CH2 冻结比较在 CNT=37 时请求 DMA。
    // 注入转换约 8 us，读取延后 25 us，结果在下一次注入完成前保持稳定。
    TIM3->CHCTLR1 = TIM_OC1M;
    TIM3->CCER = TIM_CC1E | TIM_CC2E;
    TIM3->SWEVGR = TIM_UG;
    TIM3->INTFR = 0U;
    // 不配置 GPIO 复用输出或 TIM3 中断；仅 CH2 发 DMA 请求，不启用 ADC 自身 DMA。
    ADC1->CTLR2 = (ADC1->CTLR2 & ~ADC_JEXTSEL) |
                  ADC_ExternalTrigInjecConv_T3_CC1 | ADC_JEXTTRIG;
    ADC1->STATR = ~(uint32_t)(ADC_JEOC | ADC_JSTRT);
    // TIM3_CH2 映射 DMA1 通道 2；请求源决定时机，PADDR 指向 ADC1 的注入结果。
    DMA1_Channel2->PADDR = (uint32_t)&ADC1->IDATAR1;
    DMA1_Channel2->MADDR = (uint32_t)currentDetect.dmaSamples;
    DMA1_Channel2->CNTR = CURRENT_DMA_SAMPLE_COUNT;
    DMA1_Channel2->CFGR = DMA_CFGR2_MINC | DMA_CFGR2_CIRC |
                          DMA_CFGR2_PSIZE_0 | DMA_CFGR2_MSIZE_0 |
                          DMA_CFGR2_PL | DMA_CFGR2_HTIE | DMA_CFGR2_TCIE | DMA_CFGR2_TEIE;
    // CPU 优先级：SysTick > 电压看门狗 > 电流 DMA > PD；日志 DMA 无中断。
    NVIC_SetPriority(DMA1_Channel2_IRQn, 0x80U);
    NVIC_ClearPendingIRQ(DMA1_Channel2_IRQn);
    NVIC_EnableIRQ(DMA1_Channel2_IRQn);
    __asm volatile("fence rw, rw" ::: "memory");
    DMA1_Channel2->CFGR |= DMA_CFGR2_EN;
    TIM3->DMAINTENR = TIM_CC2DE;
    TIM3->CTLR1 |= TIM_CEN;

    // 4. 首个半区约 1.6 ms；留出 5 ms，避免把未满 32 个样本误判为启动失败。
    const uint32_t timerStart_ms = BSP_GetTick1ms();
    while(currentDetect.sampleCount == 0U && currentDetect.samplingFault == 0U &&
          (uint32_t)(BSP_GetTick1ms() - timerStart_ms) < CURRENT_DMA_START_TIMEOUT_MS)
    {
    }
    if(currentDetect.sampleCount == 0U) stopSampling(BSP_CURRENT_SAMPLING_FAULT_START);
    const uint32_t timerSamples = currentDetect.sampleCount;
    const uint16_t timerCount = TIM3->CNT;
    const uint16_t timerFlags = TIM3->INTFR;
    const uint32_t adcFlags = ADC1->STATR;
    LOG("[CURRENT] DMA probe samples=");
    LOG_U32(timerSamples);
    LOG(" CNT=");
    LOG_U32(timerCount);
    LOG(" INTFR=");
    LOG_HEX16(timerFlags);
    LOG(" ADC_STATR=");
    LOG_HEX32(adcFlags);
    LOG(" IRQ_en=");
    LOG_U32(NVIC_GetStatusIRQ(DMA1_Channel2_IRQn));
    LOG(" IRQ_pending=");
    LOG_U32(NVIC_GetPendingIRQ(DMA1_Channel2_IRQn));
    LOG(" sampling_fault=");
    LOG_U32(currentDetect.samplingFault);
    LOG_NL();

    LOG("[CURRENT] nominal zero ADC=");
    LOG_U32(currentDetect.zeroRaw);
    LOG(" period=");
    LOG_U32(BSP_CURRENT_SAMPLE_PERIOD_US);
    LOG("us filter K=");
    LOG_U32(BSP_CURRENT_FILTER_WINDOW);
    LOG(" block=");
    LOG_U32(BSP_CURRENT_DMA_BLOCK_SAMPLES);
    LOG(" publish_us=");
    LOG_U32(BSP_CURRENT_SAMPLE_PERIOD_US * BSP_CURRENT_DMA_BLOCK_SAMPLES);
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
    LOG(" DMA2_CFGR=");
    LOG_HEX32(DMA1_Channel2->CFGR);
    LOG(" CNTR=");
    LOG_U32(DMA1_Channel2->CNTR);
    LOG_NL();
}

// ============================================================================
// 电流统一换算，负责将 Q8 原始码扣除标称零点并换算为有符号 mA。
// ============================================================================
// 均值和瞬时快照共用此换算；原始码必须位于 12 位 ADC 对应的 Q8 范围，不执行滤波。
static int32_t rawQ8To_mA(int32_t rawQ8)
{
    const int32_t deltaQ8 = rawQ8 -
                           (int32_t)currentDetect.zeroRaw * (int32_t)CURRENT_FILTER_FRACTION;
    // 用幅值完成对称四舍五入，最终恢复原符号；这不是对输出电流取绝对值。
    // 12 位 ADC 的 Q8 差值范围有限，取负不会遇到 INT32_MIN 溢出。
    const uint32_t magnitudeQ8 = (uint32_t)((deltaQ8 < 0) ? -deltaQ8 : deltaQ8);
    const uint32_t deltaRaw = (magnitudeQ8 + CURRENT_FILTER_FRACTION / 2U) /
                             CURRENT_FILTER_FRACTION;
    // 分子分母约去 5；乘法保留为无符号，覆盖 ADC 满量程时仍不发生 32 位溢出。
    const uint32_t scale = (BSP_SOURCE_VOLTAGE_ADC_MAX / 5U) *
                           BSP_OPA_ISP1_GAIN * BSP_CURRENT_SHUNT_MOHM;
    const int32_t magnitude_mA = (int32_t)((deltaRaw * BSP_SOURCE_VOLTAGE_REFERENCE_MV * 200U +
                                         scale / 2U) / scale);
    return (deltaQ8 < 0) ? -magnitude_mA : magnitude_mA;
}

// ============================================================================
// 电流均值读取，负责返回 DMA 中断已换算并发布的有符号 mA 快照。
// ============================================================================
// 仅读取一次 32 位均值快照，不执行换算或滤波；首个有效半区完成前为 0。
// 允许由 SysTick 抢占 DMA 中断后读取上一份完整均值，保留零点偏移或零漂产生的负值。
int32_t BSP_GetCurrentAverage_mA(void)
{
    return currentDetect.average_mA;
}

// ============================================================================
// 电流故障读取，负责返回首次超限时保存的平均电流。
// ============================================================================
int32_t BSP_GetCurrentFault_mA(void)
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
// 电流瞬时快照读取，负责返回最近一次有效 DMA 中断入口样本对应的有符号 mA。
// ============================================================================
// 仅读取已保存的 32 位快照，不等待转换、不读取活动半区、不执行滤波。
int32_t BSP_GetCurrentInstant_mA(void)
{
    return currentDetect.instant_mA;
}

// ============================================================================
// 电流零点读取，负责返回换算时扣除的标称零点，供主循环诊断。
// ============================================================================
uint16_t BSP_GetCurrentZeroRaw(void)
{
    return currentDetect.zeroRaw;
}

// ============================================================================
// 电流采样计数读取，负责返回 DMA 中断实际处理的累计样本数。
// ============================================================================
uint32_t BSP_GetCurrentSampleCount(void)
{
    return currentDetect.sampleCount;
}

// ============================================================================
// 电流采样故障读取，负责返回初始化或 DMA 中断锁存的首次失败原因。
// ============================================================================
uint8_t BSP_GetCurrentSamplingFault(void)
{
    return currentDetect.samplingFault;
}

// ============================================================================
// 电流 DMA 中断，负责每 32 个样本递推 K=16 均值，换算为 mA 后发布。
// ============================================================================
// 1. 捕获中断入口的瞬时 ADC9 原始码；检查 DMA 错误、半区覆盖及 ADC 停滞。
// 2. 仅消费已完成半区，逐样本更新局部 Q8 均值，不读取 DMA 正在写入的半区。
// 3. 将滤波均值及入口快照换算为 mA，确认半区未被覆盖，再发布结果及诊断数据。
// 不打印日志，瞬时 mA 仅换算一次且不参与滤波；IN17 规则组和看门狗不受此中断控制。
void DMA1_Channel2_IRQHandler(void)
{
    // 1. 先捕获入口处最近完成的转换；中断延迟时，它可能晚于已完成半区的末尾样本。
    const int32_t instantRaw = (int32_t)(ADC1->IDATAR1 & BSP_SOURCE_VOLTAGE_ADC_MAX);
    // 同时出现半满和全满说明处理晚于半区借用期限，不能再使用可能被覆盖的数据。
    const uint32_t flags = DMA1->INTFR;
    const uint32_t completed = flags & (DMA_HTIF2 | DMA_TCIF2);
    if((flags & DMA_TEIF2) != 0U)
    {
        stopSampling(BSP_CURRENT_SAMPLING_FAULT_DMA);
        return;
    }
    if(completed == 0U) return;
    if(completed == (DMA_HTIF2 | DMA_TCIF2))
    {
        stopSampling(BSP_CURRENT_SAMPLING_FAULT_OVERRUN);
        return;
    }
    // 定时器可在 ADC 停滞时继续搬运旧值；每个半区必须至少见到一次新的 JEOC。
    if((ADC1->STATR & ADC_JEOC) == 0U)
    {
        stopSampling(BSP_CURRENT_SAMPLING_FAULT_ADC);
        return;
    }
    ADC1->STATR = ~(uint32_t)(ADC_JEOC | ADC_JSTRT);

    // 2. 归还已完成事件；另一半区完成前，本半区始终仅由 CPU 读取。
    const uint32_t offset = (completed == DMA_HTIF2) ? 0U : BSP_CURRENT_DMA_BLOCK_SAMPLES;
    const uint32_t nextCompletion = (completed == DMA_HTIF2) ? DMA_TCIF2 : DMA_HTIF2;
    DMA1->INTFCR = (completed == DMA_HTIF2) ? DMA_CHTIF2 : DMA_CTCIF2;
    __asm volatile("fence rw, rw" ::: "memory");
    int32_t averageQ8 = currentDetect.filterRawQ8;
    uint32_t index = 0U;
    uint32_t raw = 0U;
    if(currentDetect.ready == 0U)
    {
        raw = currentDetect.dmaSamples[offset] & BSP_SOURCE_VOLTAGE_ADC_MAX;
        averageQ8 = (int32_t)(raw * CURRENT_FILTER_FRACTION);
        index = 1U;
    }
    for(; index < BSP_CURRENT_DMA_BLOCK_SAMPLES; ++index)
    {
        raw = currentDetect.dmaSamples[offset + index] & BSP_SOURCE_VOLTAGE_ADC_MAX;
        const int32_t rawQ8 = (int32_t)(raw * CURRENT_FILTER_FRACTION);
        averageQ8 += (rawQ8 - averageQ8) / (int32_t)BSP_CURRENT_FILTER_WINDOW;
    }

    // 3. 滤波后立即将均值换算为 mA；瞬时值共用零点和比例，不经过滤波。
    const int32_t average_mA = rawQ8To_mA(averageQ8);
    const int32_t instant_mA = rawQ8To_mA(instantRaw * (int32_t)CURRENT_FILTER_FRACTION);
    // 若处理期间另一半区已满或 DMA 出错，放弃局部结果并刹车，不发布混杂均值。
    __asm volatile("fence rw, rw" ::: "memory");
    const uint32_t latestFlags = DMA1->INTFR;
    if((latestFlags & DMA_TEIF2) != 0U)
    {
        stopSampling(BSP_CURRENT_SAMPLING_FAULT_DMA);
        return;
    }
    if((latestFlags & nextCompletion) != 0U)
    {
        stopSampling(BSP_CURRENT_SAMPLING_FAULT_OVERRUN);
        return;
    }
    currentDetect.filterRawQ8 = averageQ8;
    currentDetect.average_mA = average_mA;
    currentDetect.instant_mA = instant_mA;
    currentDetect.latestRaw = (uint16_t)raw;
    currentDetect.sampleCount += BSP_CURRENT_DMA_BLOCK_SAMPLES;
    currentDetect.ready = 1U;
}

// ============================================================================
// 电流故障停机，负责立即刹车并仅保存第一次超限的电流快照。
// ============================================================================
void BSP_CurrentDetect_Trip(int32_t current_mA)
{
    BSP_GateDriver_Brake();
    if(currentDetect.fault_mA == 0) currentDetect.fault_mA = current_mA;
}
