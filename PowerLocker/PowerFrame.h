#ifndef CH32M_40KHZDRIVER_POWERFRAME_H
#define CH32M_40KHZDRIVER_POWERFRAME_H

#include <stdint.h>
#include "PowerConfig.h"

#define POWER_FRAME_PENDING 0U
#define POWER_FRAME_READY 1U
#define POWER_FRAME_INVALID 2U

// 一条已完成的测量记录；由 manager 填入实际提交的频率及步数，帧采集器提供电流。
typedef struct
{
    // 当前 PWM 的整数 Hz，用于初扫曲线及日志；按定时器时钟四舍五入。
    uint32_t frequency_Hz;
    // 本帧末段加权后的有符号 mA，保留零漂负值。
    int32_t current_mA;
    // 相对于中心频率的绝对步数，扰动和恢复均使用此值。
    int32_t step;
} PowerPoint;

// manager 持有的唯一帧采集器，初扫和追踪共用；仅由主循环访问。
typedef struct
{
    // 当前帧起点，使用无符号减法处理毫秒计数回绕。
    uint32_t started_ms;
    // 本帧独立稳定等待时长；初扫和追踪使用各自的配置。
    uint32_t settle_ms;
    // 实际进入采集窗口的时刻，供初扫日志核对等待时长。
    uint32_t sampleStarted_ms;
    // 最近观察到的 DMA 累计采样数，负责去重并识别采集窗口内漏读。
    uint32_t lastSampleCount;
    // 本帧已收集的末段均值，按时间顺序存放。
    int32_t samples_mA[POWER_FRAME_MAX_UPDATES];
    // 本帧完成后的加权电流，仅在 Service 返回 READY 时有效。
    int32_t current_mA;
    // 当前窗口内已接收的更新数。
    uint8_t count;
    // 已进入末段采集窗口，进入时仅建立计数基准。
    uint8_t collecting;
    // 窗口漏读或更新数超出容量时置 1，本帧不得用于比较。
    uint8_t invalid;
} PowerFrame;

// ============================================================================
// 帧采集开始，负责丢弃上一帧窗口并建立本帧时间、采样计数基准。
// ============================================================================
// self 必须由静态实例持有；每次改频或开始下一帧时调用，不控制 ADC 和 DMA。
// settle_ms 由调用方按初扫或追踪阶段传入，之后再采集 POWER_FRAME_SAMPLE_MS。
void PowerFrame_Begin(PowerFrame *self, uint32_t now_ms, uint32_t sampleCount, uint32_t settle_ms);

// ============================================================================
// 帧采集服务，负责等待稳定、收集新均值，并在帧结束时按宏权重评分。
// ============================================================================
// countStep 是一次 DMA 发布增加的实际采样数；输入均值与采样计数必须属于同一批发布。
// READY 或 INVALID 后调用方必须重新 Begin；不补造漏读样本、不重复使用旧快照。
uint8_t PowerFrame_Service(PowerFrame *self, uint32_t now_ms, uint32_t sampleCount,
                           int32_t current_mA, uint32_t countStep);

#endif // CH32M_40KHZDRIVER_POWERFRAME_H
