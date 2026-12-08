#include "PowerFrame.h"

// 编译期百分比权重，前三项用于三次更新，后一组用于四次更新。
static const int32_t weights3[3] =
{
    POWER_FRAME_WEIGHT3_FIRST, POWER_FRAME_WEIGHT3_SECOND, POWER_FRAME_WEIGHT3_THIRD
};
static const int32_t weights4[POWER_FRAME_MAX_UPDATES] =
{
    POWER_FRAME_WEIGHT4_FIRST, POWER_FRAME_WEIGHT4_SECOND,
    POWER_FRAME_WEIGHT4_THIRD, POWER_FRAME_WEIGHT4_FOURTH
};

// ============================================================================
// 帧采集开始，负责重置时间、去重基准及采集标志，旧数组内容由 count 隔离。
// ============================================================================
void PowerFrame_Begin(PowerFrame *self, uint32_t now_ms, uint32_t sampleCount, uint32_t settle_ms)
{
    self->started_ms = now_ms;
    self->settle_ms = settle_ms;
    self->sampleStarted_ms = 0U;
    self->lastSampleCount = sampleCount;
    self->count = 0U;
    self->collecting = 0U;
    self->invalid = 0U;
}

// ============================================================================
// 帧采集服务，负责仅在末段接收不同批次的平均电流，再生成一次加权评分。
// ============================================================================
// 1. 稳定阶段只更新计数基准，采集窗口入口不借用之前发布的均值。
// 2. 窗口内每个 DMA 发布只接收一次，漏读或超过容量时标记本帧无效。
// 3. 帧结束后使用三次或四次更新的百分比权重，保留有符号电流。
uint8_t PowerFrame_Service(PowerFrame *self, uint32_t now_ms, uint32_t sampleCount,
                           int32_t current_mA, uint32_t countStep)
{
    const uint32_t elapsed_ms = now_ms - self->started_ms;
    // 1. ADC 始终运行；这里只决定哪些已发布数据计入算法。
    if(elapsed_ms < self->settle_ms)
    {
        self->lastSampleCount = sampleCount;
        return POWER_FRAME_PENDING;
    }
    if(elapsed_ms < self->settle_ms + POWER_FRAME_SAMPLE_MS)
    {
        if(self->collecting == 0U)
        {
            self->collecting = 1U;
            self->sampleStarted_ms = now_ms;
            self->lastSampleCount = sampleCount;
            return POWER_FRAME_PENDING;
        }
        // 2. 无符号差值也覆盖 DMA 累计计数的自然回绕。
        const uint32_t advanced = sampleCount - self->lastSampleCount;
        if(advanced == 0U) return POWER_FRAME_PENDING;
        self->lastSampleCount = sampleCount;
        if(advanced != countStep || self->count == POWER_FRAME_MAX_UPDATES)
        {
            self->invalid = 1U;
            return POWER_FRAME_PENDING;
        }
        self->samples_mA[self->count++] = current_mA;
        return POWER_FRAME_PENDING;
    }

    // 3. 当前 ADC 换算范围及百分比权重的加权和可由 int32_t 容纳。
    if(self->invalid != 0U || (self->count != 3U && self->count != 4U))
        return POWER_FRAME_INVALID;
    const int32_t *const weights = (self->count == 3U) ? weights3 : weights4;
    int32_t weighted_mA = 0;
    for(uint8_t index = 0U; index < self->count; ++index)
        weighted_mA += self->samples_mA[index] * weights[index];
    self->current_mA = (weighted_mA >= 0) ? (weighted_mA + 50) / 100 : (weighted_mA - 50) / 100;
    return POWER_FRAME_READY;
}
