//
// Created by dxxdx on 2026/12/8.
//

#ifndef CH32M_40KHZDRIVER_POWERLOCKER_H
#define CH32M_40KHZDRIVER_POWERLOCKER_H

#include "PowerFrame.h"

#define POWER_LOCKER_RUN 0U
#define POWER_LOCKER_PLUS1 1U
#define POWER_LOCKER_PLUS2 2U
#define POWER_LOCKER_MINUS1 3U
#define POWER_LOCKER_MINUS2 4U
#define POWER_LOCKER_ANALYZE 5U
#define POWER_LOCKER_HOLD 0U
#define POWER_LOCKER_CHANGE 1U
#define POWER_LOCKER_RESCAN 2U

// manager 持有的局部追踪器；只处理已完成帧和毫秒时间，不直接访问硬件。
typedef struct
{
    // 当前运行频率及经过 1/4 递推更新的电流基准。
    PowerPoint running;
    // 本轮四个固定扰动频点的逐帧记录，采集时只有 probeCount 之前的内容有效。
    // Init 不擦除数组，manager 必须在分析返回后立即读取本轮记录打日志，下一轮扰动会覆盖。
    PowerPoint probes[POWER_PERTURB_POINT_COUNT];
    // 当前运行阶段的起点，扰动和分析时间不计入运行时长。
    uint32_t runStarted_ms;
    // 当前运行频率下最近完成帧的电流，供80 ms到期及运行终点更新基准。
    int32_t latestRun_mA;
    // 下一次要求 manager 提交的绝对步数，始终相对于中心配置。
    int32_t targetStep;
    // 当前运行阶段已经完成的均值更新数。
    uint32_t runUpdates;
    // 本轮已保存的扰动帧数。
    uint16_t probeCount;
    // 当前扰动频点已保存的帧数。
    uint16_t pointFrames;
    // 连续无明显差异的扰动轮数；明显上升/下降或全扫后Init清零，内部重启运行时保留。
    uint8_t noImproveCount;
    // RUN、四个扰动及 ANALYZE，全部仅由本模块维护。
    uint8_t state;
} PowerLocker;

// ============================================================================
// 局部追踪初始化，负责保存选定的运行点并重新开始完整运行计时。
// ============================================================================
// manager必须同时提交此频率，并开始新的稳定等待帧；上电及完整扫频后调用，清零连续确认计数。
void PowerLocker_Init(PowerLocker *self, const PowerPoint *best, uint32_t now_ms);

// ============================================================================
// 局部追踪服务，负责运行基准更新、四个扰动采集及最大帧分析。
// ============================================================================
// newFrame 为 1 时 point 是刚完成的当前频率记录；为 0 时不借用 point 内容。
// 返回 CHANGE 时 manager 必须提交 targetStep 并重新开始帧；包括扰动后恢复原运行点。
// HOLD保持当前PWM；RESCAN表示连续POWER_RESCAN_CONFIRM_COUNT轮全部帧都在门槛内，必须全扫。
// 有明显上升则换最大帧，只有明显下降则保留原点，二者均清零计数。
// 首次全部接近时计数加1并返回CHANGE恢复原点，重新运行1500 ms，下一轮再确认。
uint8_t PowerLocker_Service(PowerLocker *self, uint32_t now_ms,
                            const PowerPoint *point, uint8_t newFrame);


#endif //CH32M_40KHZDRIVER_POWERLOCKER_H
