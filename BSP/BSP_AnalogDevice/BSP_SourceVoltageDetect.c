#include "BSP_SourceVoltageDetect.h"
#include "BSP_GateDriver.h"
#include "BSP_PD.h"
#include "log_ch32.h"

// 最高PD档位的上门限必须能由ADC表示，不能把超量程阈值写入12位看门狗寄存器。
#if WANTED_VOLTAGE * 1000U * (100U + BSP_SOURCE_VOLTAGE_OVERVOLTAGE_PERCENT) / 100U > \
    BSP_SOURCE_VOLTAGE_REFERENCE_MV * BSP_SOURCE_VOLTAGE_DIVIDER
#error "PD overvoltage threshold exceeds the source voltage ADC measurement range"
#endif

// 本模块持有首次故障快照；仅由上电初始化清零、ADC 中断更新，主循环只读。
typedef struct
{
    // 中断入口读取的 IN17 原始码，仅在 captured 为 1 时作为越界证据。
    volatile uint16_t raw;
    // 原始码确实超出硬件门限时置 1；正常读数不能作为故障电压报告。
    volatile uint8_t captured;
    // 快照更新完成后置 1，故障不会自动恢复。
    volatile uint8_t detected;
} SourceVoltageFaultSnapshot;

static SourceVoltageFaultSnapshot sourceVoltageFault;

void ADC_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));

// ============================================================================
// 电源电压看门狗初始化，负责将最终PD档位的过压、欠压窗口转换为ADC码并启动保护。
// ============================================================================
// 1. 暂停 ADC 中断，根据已锁定的 PD 电压计算门限。
// 2. 配置看门狗仅监视 IN17，禁止硬件复位，清除旧标志并使能越界中断。
// 3. 启动 IN17 连续转换，不占用定时器，不生成每次转换完成中断。
void BSP_SourceVoltageWatchdog_Init(void)
{
    // 1. 暂停 ADC 中断，根据已锁定的 PD 电压计算门限。
    NVIC_DisableIRQ(ADC_IRQn);
    ADC1->CTLR1 &= ~(ADC_AWDIE | ADC_AWD_OVFIE | ADC_AWD_DNFIE | ADC_AWDEN | ADC_JAWDEN);
    const uint32_t target_mV = BSP_GetPDTargetVoltage_mV();
    const uint32_t low_mV = target_mV * (100U - BSP_SOURCE_VOLTAGE_UNDERVOLTAGE_PERCENT) / 100U;
    const uint32_t high_mV = target_mV * (100U + BSP_SOURCE_VOLTAGE_OVERVOLTAGE_PERCENT) / 100U;
    const uint32_t fullScale_mV = BSP_SOURCE_VOLTAGE_REFERENCE_MV * BSP_SOURCE_VOLTAGE_DIVIDER;
    // 下限向上取整，上限向下取整，使窗口内的原始码均位于物理电压允许范围内。
    ADC1->WDLTR = (low_mV * BSP_SOURCE_VOLTAGE_ADC_MAX + fullScale_mV - 1U) / fullScale_mV;
    ADC1->WDHTR = high_mV * BSP_SOURCE_VOLTAGE_ADC_MAX / fullScale_mV;

    // 2. 配置看门狗仅监视 IN17，禁止硬件复位，清除旧标志并使能越界中断。
    ADC1->CTLR3 &= ~(ADC_AWD_SCAN | ADC_AWD0_RST_EN | ADC_AWD0_RES);
    ADC1->STATR = ~(uint32_t)(ADC_AWD | AWD_OVF | AWD_DNF);
    sourceVoltageFault.raw = 0U;
    sourceVoltageFault.captured = 0U;
    sourceVoltageFault.detected = 0U;
    ADC1->CTLR1 = (ADC1->CTLR1 & ~ADC_AWDCH) |
                  ADC_Channel_17 | ADC_AWDSGL | ADC_AWDEN | ADC_JAWDEN | ADC_AWDIE;
    // SysTick 最高，电压保护次之，再是电流 DMA 和 PD 维护。
    NVIC_SetPriority(ADC_IRQn, 0x40U);
    NVIC_ClearPendingIRQ(ADC_IRQn);
    NVIC_EnableIRQ(ADC_IRQn);

    // 3. 启动 IN17 连续转换，不占用定时器，不生成每次转换完成中断。
    ADC1->CTLR2 |= ADC_CONT | ADC_EXTTRIG | ADC_SWSTART;
    // 只在上电主循环中打印一次实际窗口，降档后无需手动修改保护电压。
    LOG("[VBUS] watchdog target=");
    LOG_U32(target_mV);
    LOG("mV low=");
    LOG_U32(low_mV);
    LOG("mV high=");
    LOG_U32(high_mV);
    LOG("mV\r\n");
}

// ============================================================================
// 电源电压故障读取，负责返回由 ADC 中断维护的锁存状态。
// ============================================================================
uint8_t BSP_GetSourceVoltageFault(void)
{
    return sourceVoltageFault.detected;
}

// ============================================================================
// 电源故障电压读取，负责换算已锁存的越界快照，不重新采样。
// ============================================================================
uint32_t BSP_GetSourceVoltageFault_mV(void)
{
    if(sourceVoltageFault.captured == 0U) return BSP_SOURCE_VOLTAGE_INVALID_MV;
    return BSP_SourceVoltageRawTo_mV(sourceVoltageFault.raw);
}

// ============================================================================
// ADC 中断，仅负责电压看门狗的故障保护。
// ============================================================================
// 1. 优先处理已使能的电压看门狗事件。
// 2. 先读取一次原始结果，再分发给 BSP_GateDriver_Brake 撤销 PWM 输出并禁止自动恢复。
// 3. 校验并保存越界快照，锁存故障并屏蔽重复中断；不打印日志、不复位 MCU。
void ADC_IRQHandler(void)
{
    // 1. 优先处理已使能的电压看门狗事件。
    if((ADC1->STATR & ADC_AWD) != 0U && (ADC1->CTLR1 & ADC_AWDIE) != 0U)
    {

        // 2. 先保留中断入口读数，再刹车；不清 EOC、不等待新转换，避免读取到刹车后新样本。
        const uint16_t raw = (uint16_t)(ADC1->RDATAR & BSP_SOURCE_VOLTAGE_ADC_MAX);
        BSP_GateDriver_Brake();

        // 3. 连续转换可能已覆盖触发值；只有实际越界的读数才标记为有效快照。
        // 最后发布 detected，主循环见到故障时，快照已经写入完成。
        sourceVoltageFault.raw = raw;
        sourceVoltageFault.captured = (raw < ADC1->WDLTR || raw > ADC1->WDHTR) ? 1U : 0U;
        sourceVoltageFault.detected = 1U;
        ADC1->CTLR1 &= ~ADC_AWDIE;
        ADC1->STATR = ~(uint32_t)(ADC_AWD | AWD_OVF | AWD_DNF);
        ADC1->CTLR3 &= ~ADC_AWD0_RES;
    }
}
