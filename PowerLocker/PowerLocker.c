//
// Created by dxxdx on 2026/12/8.
//

#include "PowerLocker.h"

// 四个偏移均相对于运行基准，禁止在当前扰动上累计。
static const int32_t perturbSteps[POWER_PERTURB_STATE_COUNT] =
{
    POWER_PERTURB_PLUS1_STEP, POWER_PERTURB_PLUS2_STEP,
    POWER_PERTURB_MINUS1_STEP, POWER_PERTURB_MINUS2_STEP
};

// ============================================================================
// 内部运行重启，负责重置本轮采集及运行计时，保留连续无改善确认计数。
// ============================================================================
static void restartRun(PowerLocker *self, uint32_t now_ms)
{
    self->latestRun_mA = self->running.current_mA;
    self->targetStep = self->running.step;
    self->runStarted_ms = now_ms;
    self->runUpdates = 0U;
    self->probeCount = 0U;
    self->pointFrames = 0U;
    self->state = POWER_LOCKER_RUN;
}

// ============================================================================
// 外部运行初始化，负责保存全扫选点、清零连续确认计数并建立完整运行时长。
// ============================================================================
void PowerLocker_Init(PowerLocker *self, const PowerPoint *best, uint32_t now_ms)
{
    self->running = *best;
    self->noImproveCount = 0U;
    restartRun(self, now_ms);
}

// ============================================================================
// 局部追踪服务，负责按运行、固定扰动及分析状态推进，不等待时间或硬件。
// ============================================================================
// 1. 每80 ms递推一次基准，1500 ms终点补末次更新并开始扰动，不延长到下一更新间隔。
// 2. 每个固定扰动仅记录一个有效帧，再切换到相对于同一运行基准的下一个目标。
// 3. 明显上升则换点，只有下降则保留，均清零计数；全部接近须连续两轮确认后才全扫。
uint8_t PowerLocker_Service(PowerLocker *self, uint32_t now_ms,
                            const PowerPoint *point, uint8_t newFrame)
{
    // 1. 到期点从同一个起点计算，避免逐次使用 now 导致运行阶段累计漂移。
    if(self->state == POWER_LOCKER_RUN)
    {
        if(newFrame != 0U) self->latestRun_mA = point->current_mA;
        uint32_t updateAt_ms = (self->runUpdates + 1U) * POWER_RUN_UPDATE_MS;
        // 最后一次到期点夹到1500 ms，避免80 ms步进将运行阶段拖到1520 ms。
        if(updateAt_ms > POWER_RUN_DURATION_MS) updateAt_ms = POWER_RUN_DURATION_MS;
        if((uint32_t)(now_ms - self->runStarted_ms) < updateAt_ms)
            return POWER_LOCKER_HOLD;
        self->running.current_mA +=
            (self->latestRun_mA - self->running.current_mA) / POWER_RUN_FILTER_DIVISOR;
        ++self->runUpdates;
        if(self->runUpdates < POWER_RUN_UPDATE_COUNT) return POWER_LOCKER_HOLD;
        self->probeCount = 0U;
        self->pointFrames = 0U;
        self->state = POWER_LOCKER_PLUS1;
        self->targetStep = self->running.step + perturbSteps[0];
        return POWER_LOCKER_CHANGE;
    }

    // 2. 不同扰动不相互累计，静态记录区按 +1、+2、-1、-2 的顺序填写。
    if(self->state != POWER_LOCKER_ANALYZE)
    {
        if(newFrame == 0U) return POWER_LOCKER_HOLD;
        self->probes[self->probeCount++] = *point;
        ++self->pointFrames;
        if(self->pointFrames < POWER_PERTURB_FRAMES) return POWER_LOCKER_HOLD;
        self->pointFrames = 0U;
        if(self->state == POWER_LOCKER_MINUS2)
        {
            self->state = POWER_LOCKER_ANALYZE;
            return POWER_LOCKER_HOLD;
        }
        ++self->state;
        self->targetStep = self->running.step + perturbSteps[self->state - POWER_LOCKER_PLUS1];
        return POWER_LOCKER_CHANGE;
    }

    // 3. 同时检查最大值和最小值，避免等高邻点屏蔽其他明显下降的扰动帧。
    uint16_t bestIndex = 0U;
    int32_t minimum_mA = self->probes[0].current_mA;
    for(uint16_t index = 1U; index < self->probeCount; ++index)
    {
        if(self->probes[index].current_mA > self->probes[bestIndex].current_mA)
            bestIndex = index;
        if(self->probes[index].current_mA < minimum_mA)
            minimum_mA = self->probes[index].current_mA;
    }
    const int32_t maximumDifference_mA = self->probes[bestIndex].current_mA - self->running.current_mA;
    const int32_t minimumDifference_mA = minimum_mA - self->running.current_mA;
    // 等价于逐帧判断 |扰动电流 - 基准| > 门槛；必须全部处于门槛内才视为平坦。
    const uint8_t hasImprove = (maximumDifference_mA > (int32_t)IMPROVE_THRESHOLD ||
                               minimumDifference_mA < -(int32_t)IMPROVE_THRESHOLD) ? 1U : 0U;
    if(hasImprove == 0U)
    {
        if(self->noImproveCount < POWER_RESCAN_CONFIRM_COUNT) ++self->noImproveCount;
        if(self->noImproveCount >= POWER_RESCAN_CONFIRM_COUNT) return POWER_LOCKER_RESCAN;
    }
    else
    {
        self->noImproveCount = 0U;
        if(maximumDifference_mA > (int32_t)IMPROVE_THRESHOLD) self->running = self->probes[bestIndex];
    }
    // 首次无改善也恢复原频率；只重启本轮计时，不能调用会清零连续计数的Init。
    restartRun(self, now_ms);
    return POWER_LOCKER_CHANGE;
}
