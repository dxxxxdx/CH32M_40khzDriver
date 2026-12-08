#include "PowerManager_ch32.h"
#include "BSP_Clock.h"
#include "BSP_GateDriver.h"
#include "BSP_AnalogDevice/BSP_CurrentDetect.h"
#include "BSP_AnalogDevice/BSP_SourceVoltageDetect.h"
#include "log_ch32.h"

// 采集窗口必须容纳 3～4 次实际 DMA 发布；调大窗口或调整 ADC 批次时需要同步调整评分规则。
#define POWER_CURRENT_PUBLISH_US (BSP_CURRENT_SAMPLE_PERIOD_US * BSP_CURRENT_DMA_BLOCK_SAMPLES)
#if POWER_FRAME_SAMPLE_MS * 1000U < 3U * POWER_CURRENT_PUBLISH_US || \
    POWER_FRAME_SAMPLE_MS * 1000U > 4U * POWER_CURRENT_PUBLISH_US
#error "Power frame sampling window must contain three or four DMA updates"
#endif

// ============================================================================
// 本板输入读取，负责用计数前后校验取得同一 DMA 批次的平均电流及采样计数。
// ============================================================================
// 主循环不会观察到 ISR 执行中途的发布；若期间被一次完整 DMA 中断抢占则重新读取。
static void readInput(PowerInput *input)
{
    uint32_t before;
    do
    {
        before = BSP_GetCurrentSampleCount();
        input->current_mA = BSP_GetCurrentAverage_mA();
        input->sampleCount = BSP_GetCurrentSampleCount();
    } while(before != input->sampleCount);
    input->now_ms = BSP_GetTick1ms();
    // 已使能全桥意味着启动采样检查通过；运行中不能把计数自然回绕到 0 误判为未就绪。
    input->enabled = (BSP_GetGateDriverEnabled() != 0U &&
        BSP_GetSourceVoltageFault() == 0U && BSP_GetCurrentFault_mA() == 0 &&
        BSP_GetCurrentSamplingFault() == 0U) ? 1U : 0U;
}

// ============================================================================
// 本板 PWM 成组提交，负责更新待提交 ARR、CCR 并交给现有 BSP 校验及预装载。
// ============================================================================
// 无效时恢复待提交内存，保持原硬件配置；不调用输出使能，不清除故障。
static uint8_t setPwm(uint16_t arr, uint16_t ccr)
{
    const uint16_t oldArr = g_GateDriverConfig.arr;
    const uint16_t oldCcr = g_GateDriverConfig.ccr;
    g_GateDriverConfig.arr = arr;
    g_GateDriverConfig.ccr = ccr;
    if(BSP_GateDriver_Commit() == BSP_GATE_DRIVER_COMMIT_OK) return 1U;
    g_GateDriverConfig.arr = oldArr;
    g_GateDriverConfig.ccr = oldCcr;
    return 0U;
}

PowerManager g_PowerManager =
{
    .ports =
    {
        .timerClock_Hz = SystemCoreClock,
        .sampleCountStep = BSP_CURRENT_DMA_BLOCK_SAMPLES,
        .readInput = readInput,
        .setPwm = setPwm,
        .brake = BSP_GateDriver_Brake,
    },
    .log = &g_Log,
};
