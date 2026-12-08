//
// Created by dxxdx on 2026/12/8.
//

#include "PowerManager.h"

// 十进制 uint32、逗号、int32 及 CRLF 的最坏行长；预留后分项写入不会形成半条记录。
#define POWER_DUMP_ROW_MAX_BYTES 24U
// 事件含时刻、前后频率、ARR、CCR、阶段和等待时间，先预留整行再分项入队。
#define POWER_EVENT_LOG_RESERVE_BYTES 160U
// 分析头尾和有符号电流数组的整行上界，随扰动帧数配置变化。
#define POWER_ANALYSIS_LOG_RESERVE_BYTES (160U + POWER_PERTURB_POINT_COUNT * 12U)

// 与 manager、locker 的状态宏顺序一致，仅用于主循环诊断输出。
static const char *const managerStateNames[] =
{
    "idle", "scan", "dump", "reserved", "track", "stopped"
};
static const char *const lockerStateNames[] =
{
    "run", "probe+1", "probe+2", "probe-1", "probe-2", "analyze"
};

// ============================================================================
// 功率状态日志，负责在事件发生很久后仍可查询当前频率及是否正在追踪。
// ============================================================================
// 1. 刷新输出及保护状态，避免 DONE 阶段沿用初扫时的使能快照。
// 2. 写入一条完整的状态记录，频率为最后成功提交的目标值，不改变硬件。
void PowerManager_LogStatus(PowerManager *self)
{
    if(POWER_LOG_STATUS == 0 ||
       (uint16_t)(LOG_BUFFER_BYTES - self->log->usedBytes) < POWER_EVENT_LOG_RESERVE_BYTES)
        return;
    // 1. 状态打印不启动采样或 PWM，只更新平台输入快照。
    self->ports.readInput(&self->input);
    // 2. DEBUG 和普通模式都显示相同的 scan、track 及扰动阶段，仅曲线输出不同。
    LogWrite(self->log, "[POWER] mode=");
    LogWrite(self->log, POWER_DEBUG_SCAN_ONLY ? "debug-tracking" : "tracking");
    LogWrite(self->log, " state=");
    LogWrite(self->log, managerStateNames[self->state]);
    LogWrite(self->log, " Hz=");
    LogWriteU32(self->log, self->point.frequency_Hz);
    LogWrite(self->log, " step=");
    LogWriteI32(self->log, self->point.step);
    LogWrite(self->log, " enabled=");
    LogWriteU32(self->log, self->input.enabled);
    if(self->state == POWER_MANAGER_TRACK)
    {
        LogWrite(self->log, " phase=");
        LogWrite(self->log, lockerStateNames[self->locker.state]);
        LogWrite(self->log, " base_Hz=");
        LogWriteU32(self->log, self->locker.running.frequency_Hz);
    }
    LogWrite(self->log, " fault=");
    LogWriteU32(self->log, self->fault);
    LogWrite(self->log, " missed_switch=");
    LogWriteU32(self->log, self->droppedSwitchLogs);
    LogWrite(self->log, "\r\n");
}

// ============================================================================
// 当前阶段帧重置，负责为初扫选择独立的较长等待，追踪仍使用原有帧等待。
// ============================================================================
static void beginFrame(PowerManager *self)
{
    const uint32_t settle_ms = (self->state == POWER_MANAGER_SCAN) ?
        POWER_SCAN_SETTLE_MS : POWER_FRAME_SETTLE_MS;
    PowerFrame_Begin(&self->frame, self->input.now_ms, self->input.sampleCount, settle_ms);
}

// ============================================================================
// 切频事件入队，负责记录前后频率、提交后的时间、计数配置及当前阶段。
// ============================================================================
// 全扫逐点默认不记录，选中最优点及运行期切频仍记录；主动过滤不计入丢日志数量。
// 仅写RAM，空间不足时不写半行；串口实际发送仍由LogService推进。
static void logPwmSwitch(PowerManager *self, uint32_t previous_Hz, uint16_t arr, uint16_t ccr)
{
    if(POWER_LOG_PWM_SWITCH == 0 ||
       (self->state == POWER_MANAGER_SCAN && POWER_LOG_SCAN_SWITCH == 0))
        return;
    if((uint16_t)(LOG_BUFFER_BYTES - self->log->usedBytes) < POWER_EVENT_LOG_RESERVE_BYTES)
    {
        ++self->droppedSwitchLogs;
        return;
    }
    LogWrite(self->log, "[PWM] switch t=");
    LogWriteU32(self->log, self->input.now_ms);
    LogWrite(self->log, " Hz=");
    if(previous_Hz == 0U)
        LogWrite(self->log, "start");
    else
        LogWriteU32(self->log, previous_Hz);
    LogWrite(self->log, "->");
    LogWriteU32(self->log, self->point.frequency_Hz);
    LogWrite(self->log, " ARR=");
    LogWriteU32(self->log, arr);
    LogWrite(self->log, " CCR=");
    LogWriteU32(self->log, ccr);
    LogWrite(self->log, " step=");
    LogWriteI32(self->log, self->point.step);
    LogWrite(self->log, " phase=");
    if(self->state == POWER_MANAGER_TRACK)
        LogWrite(self->log, lockerStateNames[self->locker.state]);
    else
        LogWrite(self->log, (self->state == POWER_MANAGER_DUMP) ? "scan-best" : managerStateNames[self->state]);
    if(self->state == POWER_MANAGER_DUMP)
    {
        LogWrite(self->log, "\r\n");
        return;
    }
    LogWrite(self->log, " wait=");
    LogWriteU32(self->log, self->frame.settle_ms);
    LogWrite(self->log, "ms\r\n");
}

// ============================================================================
// 初扫窗口事件入队，负责记录实际开始采集的时刻及已经走过的等待时间。
// ============================================================================
static void logScanSample(PowerManager *self)
{
    if(POWER_LOG_SCAN_SAMPLE == 0 ||
       (uint16_t)(LOG_BUFFER_BYTES - self->log->usedBytes) < POWER_EVENT_LOG_RESERVE_BYTES)
        return;
    LogWrite(self->log, "[SCAN] sample t=");
    LogWriteU32(self->log, self->frame.sampleStarted_ms);
    LogWrite(self->log, " step=");
    LogWriteI32(self->log, self->point.step);
    LogWrite(self->log, " waited=");
    LogWriteU32(self->log, self->frame.sampleStarted_ms - self->frame.started_ms);
    LogWrite(self->log, "ms\r\n");
}

// ============================================================================
// 扰动分析日志，负责记录判定前的基准、全部扰动帧及最终去向。
// ============================================================================
// 仅在 ANALYZE 返回后立即调用；借用本轮尚未被下一轮覆盖的 probes，count 为调用前的有效数量。
static void logAnalysis(PowerManager *self, int32_t baseline_mA, int32_t baselineStep,
                        uint16_t count, uint8_t action)
{
    if(POWER_LOG_ANALYSIS == 0 ||
       (uint32_t)(LOG_BUFFER_BYTES - self->log->usedBytes) < POWER_ANALYSIS_LOG_RESERVE_BYTES)
        return;
    LogWrite(self->log, "[POWER] analyze t=");
    LogWriteU32(self->log, self->input.now_ms);
    LogWrite(self->log, " base_step=");
    LogWriteI32(self->log, baselineStep);
    LogWrite(self->log, " base=");
    LogWriteI32(self->log, baseline_mA);
    LogWrite(self->log, "mA probes=[");
    for(uint16_t index = 0U; index < count; ++index)
    {
        if(index != 0U)
            LogWrite(self->log, (index % POWER_PERTURB_FRAMES == 0U) ? ";" : ",");
        LogWriteI32(self->log, self->locker.probes[index].current_mA);
    }
    LogWrite(self->log, "] result=");
    if(action == POWER_LOCKER_RESCAN)
        LogWrite(self->log, "rescan");
    else
    {
        if(self->locker.noImproveCount != 0U)
            LogWrite(self->log, "retry");
        else
            LogWrite(self->log, (self->locker.targetStep == baselineStep) ? "keep" : "move");
        LogWrite(self->log, " step=");
        LogWriteI32(self->log, self->locker.targetStep);
    }
    LogWrite(self->log, " no_improve=");
    LogWriteU32(self->log, self->locker.noImproveCount);
    LogWrite(self->log, "/");
    LogWriteU32(self->log, POWER_RESCAN_CONFIRM_COUNT);
    LogWrite(self->log, "\r\n");
}

// ============================================================================
// 管理器停机，负责先撤销输出，再锁存首次算法故障并记录一次原因。
// ============================================================================
static void stopManager(PowerManager *self, uint8_t fault)
{
    self->ports.brake();
    self->fault = fault;
    self->state = POWER_MANAGER_STOPPED;
    LogWrite(self->log, "[POWER] stopped code=");
    LogWriteU32(self->log, fault);
    LogWrite(self->log, "\r\n");
}

// ============================================================================
// 频点开始，负责把绝对步数换算成 ARR、CCR 并提交，再重置帧等待阶段。
// ============================================================================
// 先校验步数的 16 位计数边界，再做乘法；死区及有效脉宽由平台提交接口校验。
static uint8_t beginPoint(PowerManager *self, int32_t step)
{
    const uint32_t previous_Hz = self->point.frequency_Hz;
    const int32_t previousStep = self->point.step;
    if(step < (POWER_PWM_CENTER_ARR - 65535) / POWER_PWM_ARR_STEP ||
       step > (POWER_PWM_CENTER_ARR - 1) / POWER_PWM_ARR_STEP ||
       step < (POWER_PWM_CENTER_CCR - 65535) / POWER_PWM_CCR_STEP ||
       step > (POWER_PWM_CENTER_CCR - 1) / POWER_PWM_CCR_STEP)
        return 0U;
    const int32_t arr = POWER_PWM_CENTER_ARR - step * POWER_PWM_ARR_STEP;
    const int32_t ccr = POWER_PWM_CENTER_CCR - step * POWER_PWM_CCR_STEP;
    if(self->ports.setPwm((uint16_t)arr, (uint16_t)ccr) == 0U) return 0U;
    // 不能沿用提交前的时间和批次；从提交完成后的新输入快照开始稳定等待。
    self->ports.readInput(&self->input);
    const uint32_t period = (uint32_t)arr + 1U;
    self->point.frequency_Hz = (self->ports.timerClock_Hz + period / 2U) / period;
    self->point.step = step;
    self->frameRetries = 0U;
    beginFrame(self);
    // 用步数识别实际配置变化，避免低频时整数 Hz 舍入相同而漏记；原频率重提不算切频。
    if(previous_Hz == 0U || previousStep != step)
        logPwmSwitch(self, previous_Hz, (uint16_t)arr, (uint16_t)ccr);
    return 1U;
}

// ============================================================================
// 完整扫频开始，负责使旧曲线失效、重置输出进度并提交固定范围的第一个频点。
// ============================================================================
// 上电初扫及局部差异不显著后的重扫共用此入口；不重新初始化硬件、不清除保护或丢日志计数。
static void startScan(PowerManager *self)
{
    PowerList_Init(&self->list);
    self->dumpIndex = 0U;
    self->dumpPhase = 0U;
    self->state = POWER_MANAGER_SCAN;
    if(beginPoint(self, POWER_SCAN_FIRST_STEP) == 0U)
    {
        stopManager(self, POWER_MANAGER_FAULT_PWM);
        return;
    }
    LogWrite(self->log, "[POWER] scan start\r\n");
}

// ============================================================================
// 统一追踪入口，负责从本轮扫描最大点重建运行基准，并开始完整的1500 ms运行阶段。
// ============================================================================
// 调用前已提交最大点的PWM；DEBUG在CSV入队完成后调用，普通模式在选中最大点后直接调用。
static void startTracking(PowerManager *self)
{
    self->ports.readInput(&self->input);
    if(self->input.enabled == 0U)
    {
        stopManager(self, POWER_MANAGER_FAULT_PROTECTION);
        return;
    }
    const PowerPoint *const best = &self->list.points[self->list.bestIndex];
    PowerLocker_Init(&self->locker, best, self->input.now_ms);
    self->point.current_mA = best->current_mA;
    self->state = POWER_MANAGER_TRACK;
    beginFrame(self);
    LogWrite(self->log, "[POWER] tracking start Hz=");
    LogWriteU32(self->log, self->point.frequency_Hz);
    LogWrite(self->log, "\r\n");
}

// ============================================================================
// 扫频日志服务，负责按完整 CSV 行分批入队，日志繁忙时原位等待后续 Service。
// ============================================================================
// 仅在已提交本轮扫描最大电流的频率后运行，输出期间保持该频率；曲线保留在 self->list 中。
static void dumpScan(PowerManager *self)
{
    if(self->dumpPhase == 0U)
    {
        if(LogWrite(self->log, "[SCAN] Hz,mA\r\n") == 0U) return;
        self->dumpPhase = 1U;
    }
    if(self->dumpPhase == 1U)
    {
        if(self->dumpIndex < self->list.count)
        {
            if((uint16_t)(LOG_BUFFER_BYTES - self->log->usedBytes) < POWER_DUMP_ROW_MAX_BYTES)
                return;
            const PowerPoint *const point = &self->list.points[self->dumpIndex];
            LogWriteU32(self->log, point->frequency_Hz);
            LogWrite(self->log, ",");
            LogWriteI32(self->log, point->current_mA);
            LogWrite(self->log, "\r\n");
            ++self->dumpIndex;
            return;
        }
        self->dumpPhase = 2U;
    }
    if(LogWrite(self->log, "[SCAN] end\r\n") != 0U)
        startTracking(self);
}

// ============================================================================
// 功率管理初始化，负责读取启动条件、准备初扫并提交最低的扫描频率。
// ============================================================================
void PowerManager_Init(PowerManager *self)
{
    self->fault = 0U;
    self->dumpIndex = 0U;
    self->dumpPhase = 0U;
    self->frameRetries = 0U;
    self->droppedSwitchLogs = 0U;
    self->ports.readInput(&self->input);
    LogWrite(self->log, POWER_DEBUG_SCAN_ONLY ?
        "[POWER] mode=debug-tracking\r\n" : "[POWER] mode=tracking\r\n");
    if(self->input.enabled == 0U)
    {
        stopManager(self, POWER_MANAGER_FAULT_PROTECTION);
        return;
    }
    startScan(self);
}

// ============================================================================
// 功率管理服务，负责在不阻塞主循环的条件下推进扫频及扰动状态。
// ============================================================================
// 1. 调试输出只推进入队；活动测量阶段读取一致采样快照并检查现有保护。
// 2. 共用帧采集器等待稳定及评分，无效帧只重采，不能拿旧值补齐。
// 3. 完整扫频保存64点并提交最大点，DEBUG输出曲线后追踪，普通模式直接追踪。
// 4. 两种模式均按PowerLocker的结果提交新频率或重做完整扫频，不保留旧曲线峰值。
void PowerManager_Service(PowerManager *self)
{
    // 1. 曲线入队完成后接回追踪；故障不会自动恢复输出。
    if(self->state == POWER_MANAGER_DUMP)
    {
        dumpScan(self);
        return;
    }
    if(self->state != POWER_MANAGER_SCAN && self->state != POWER_MANAGER_TRACK) return;
    self->ports.readInput(&self->input);
    if(self->input.enabled == 0U)
    {
        stopManager(self, POWER_MANAGER_FAULT_PROTECTION);
        return;
    }

    // 2. 每个频点的少量异常帧允许重采，但不能无界等待或填入虚构样本。
    const uint8_t wasCollecting = self->frame.collecting;
    const uint8_t frameState = PowerFrame_Service(&self->frame, self->input.now_ms,
        self->input.sampleCount, self->input.current_mA, self->ports.sampleCountStep);
    if(POWER_LOG_SCAN_SAMPLE != 0 && self->state == POWER_MANAGER_SCAN &&
       wasCollecting == 0U && self->frame.collecting != 0U)
        logScanSample(self);
    if(frameState == POWER_FRAME_INVALID)
    {
        ++self->frameRetries;
        if(self->frameRetries > POWER_FRAME_MAX_RETRIES)
            stopManager(self, POWER_MANAGER_FAULT_FRAME);
        else
            beginFrame(self);
        return;
    }
    const uint8_t newFrame = (frameState == POWER_FRAME_READY) ? 1U : 0U;
    if(newFrame != 0U)
    {
        self->point.current_mA = self->frame.current_mA;
        self->frameRetries = 0U;
    }

    // 3. 初扫每帧只保存一个频点，count 决定下一个递增频率的位置。
    if(self->state == POWER_MANAGER_SCAN)
    {
        if(newFrame == 0U) return;
        if(PowerList_Service(&self->list, &self->point) == 0U)
        {
            if(beginPoint(self, POWER_SCAN_FIRST_STEP + (int32_t)self->list.count) == 0U)
                stopManager(self, POWER_MANAGER_FAULT_PWM);
            return;
        }
        const PowerPoint *const best = &self->list.points[self->list.bestIndex];
        // 选中最大点时统一使用DUMP阶段标记，切频日志显示scan-best。
        self->state = POWER_MANAGER_DUMP;
        if(beginPoint(self, best->step) == 0U)
        {
            stopManager(self, POWER_MANAGER_FAULT_PWM);
            return;
        }
        self->point.current_mA = best->current_mA;
#if !POWER_DEBUG_SCAN_ONLY
        startTracking(self);
#endif
        return;
    }

    // 4. 运行定时独立于帧完成；改频时丢弃未完成帧，重新等待完整稳定时间。
    const uint8_t wasAnalyzing = (self->locker.state == POWER_LOCKER_ANALYZE) ? 1U : 0U;
    // Init 会重置运行基准和有效数量，仅临时保存本次分析日志需要的输入。
    const int32_t analysisBaseline_mA = self->locker.running.current_mA;
    const int32_t analysisBaselineStep = self->locker.running.step;
    const uint16_t analysisCount = self->locker.probeCount;
    const uint8_t action = PowerLocker_Service(&self->locker, self->input.now_ms, &self->point, newFrame);
    if(wasAnalyzing != 0U)
        logAnalysis(self, analysisBaseline_mA, analysisBaselineStep, analysisCount, action);
    if(action == POWER_LOCKER_RESCAN)
    {
        LogWrite(self->log, "[POWER] rescan: all probe gaps <= ");
        LogWriteI32(self->log, IMPROVE_THRESHOLD);
        LogWrite(self->log, "mA\r\n");
        startScan(self);
        return;
    }
    if(action == POWER_LOCKER_CHANGE)
    {
        if(beginPoint(self, self->locker.targetStep) == 0U)
            stopManager(self, POWER_MANAGER_FAULT_PWM);
        else if(self->locker.state == POWER_LOCKER_RUN)
            self->locker.runStarted_ms = self->input.now_ms;
    }
    else if(newFrame != 0U)
    {
        beginFrame(self);
    }
}
