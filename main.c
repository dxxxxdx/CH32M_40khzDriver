#include "ch32m030.h"
#include "BSP_Init.h"
#include "log_ch32.h"
#include "PowerLocker/PowerManager_ch32.h"

int main(void)
{
    BSP_Init();
    LOG("[BOOT] CH32M 40kHz driver, tick=1ms\r\n");

    // 保护采样和 TIM1 已准备好，显式请求开启全桥；故障条件仍由底层检查。
    BSP_SetGateDriverEnabled(1U);
    LOG("[GATE] enabled=");
    LOG_U32(BSP_GetGateDriverEnabled());
    LOG_NL();

    // 初扫选择最大点后持续追踪；DEBUG 额外输出每轮扫频曲线。
    PowerManager_Init(&g_PowerManager);

    // 启动流程已经建立 1 ms 时基；500 个节拍对应 500 ms。
    uint32_t blink_start = BSP_GetTick1ms();
    // 独立记录电压日志节拍，每 1000 ms 读取一次 ADC，不受闪灯计时影响。
    uint32_t voltageLogStart = blink_start;
    // 电流日志独立计时，按配置每 3 秒输出一次。
    uint32_t currentLogStart = blink_start;
    // 首次电压故障快照仅打印一次；日志仅由主循环写入。
    uint8_t voltageFaultReported = 0U;
    uint8_t currentFaultReported = 0U;
    uint8_t currentSamplingFaultReported = 0U;

    while(1)
    {
        LogService(&g_Log);
        PowerManager_Service(&g_PowerManager);
        if(voltageFaultReported == 0U && BSP_GetSourceVoltageFault() != 0U)
        {
            const uint32_t faultVoltage_mV = BSP_GetSourceVoltageFault_mV();
            if(faultVoltage_mV != BSP_SOURCE_VOLTAGE_INVALID_MV)
            {
                LOG("[FAULT] VBUS out-of-range sample=");
                LOG_U32(faultVoltage_mV);
                LOG(" mV, PWM stopped\r\n");
            }
            else
            {
                LOG("[FAULT] VBUS out of range; trigger sample not captured, PWM stopped\r\n");
            }
            voltageFaultReported = 1U;
        }
        if(currentFaultReported == 0U && BSP_GetCurrentFault_mA() != 0)
        {
            LOG("[FAULT] current average=");
            LOG_I32(BSP_GetCurrentFault_mA());
            LOG(" mA, PWM stopped\r\n");
            currentFaultReported = 1U;
        }
        if(currentSamplingFaultReported == 0U && BSP_GetCurrentSamplingFault() != 0U)
        {
            LOG("[FAULT] current sampling code=");
            LOG_U32(BSP_GetCurrentSamplingFault());
            LOG(", PWM stopped\r\n");
            currentSamplingFaultReported = 1U;
        }
        uint32_t now = BSP_GetTick1ms();
        if((uint32_t)(now - blink_start) >= 500u)
        {
            blink_start = now;
            GPIOA->OUTDR ^= (1u << 7);

        }
        // 扫描 CSV 入队期间延后常规日志，避免插入数据行；故障日志仍在上方及时处理。
        if((uint32_t)(now - voltageLogStart) >= 1000U &&
           g_PowerManager.state != POWER_MANAGER_DUMP)
        {
            voltageLogStart = now;
            const uint32_t voltage_mV = BSP_GetSourceVoltage_mV();
            LOG("[VBUS] ");
            LOG_U32(voltage_mV);
            LOG(" mV");
            if(BSP_GetSourceVoltageFault() != 0U) LOG(" [VOLTAGE FAULT]");
            LOG_NL();
        }
        if((uint32_t)(now - currentLogStart) >= POWER_CURRENT_LOG_PERIOD_MS &&
           g_PowerManager.state != POWER_MANAGER_DUMP)
        {
            currentLogStart = now;
            PowerManager_LogStatus(&g_PowerManager);
            LOG("[CURRENT] ");
            LOG_I32(BSP_GetCurrentAverage_mA());
            LOG(" mA raw=");
            LOG_U32(BSP_GetCurrentRaw());
            LOG(" zero=");
            LOG_U32(BSP_GetCurrentZeroRaw());
            LOG(" samples=");
            LOG_U32(BSP_GetCurrentSampleCount());
            LOG(" fault_mA=");
            LOG_I32(BSP_GetCurrentFault_mA());
            LOG(" sampling_fault=");
            LOG_U32(BSP_GetCurrentSamplingFault());
            LOG_NL();
        }
    }
}
