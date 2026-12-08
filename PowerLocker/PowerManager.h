//
// Created by dxxdx on 2026/12/8.
//

#ifndef CH32M_40KHZDRIVER_POWERMANAGER_H
#define CH32M_40KHZDRIVER_POWERMANAGER_H

#include "PowerList.h"
#include "PowerLocker.h"
#include "log.h"

/*
 * PowerManager 聚合 PowerList、PowerLocker 和共用帧采集器，仅由主循环 Service 推进。
 * 参数集中在 PowerConfig.h；当前流程见同目录 PowerManagerFlow.svg。
 * 以下时间、数量和权重均为当前默认配置。
 * *   假设最优点类似二次函数，最高点的电流离散导数相当大
 *
 *
 * 1. 频率步进：
 *    中心 ARR=1799、CCR=900，对应 72 MHz 下的40 kHz；第 n 步为 ARR=1799-2*n、CCR=900-n。
 *    正步数使频率增加，每次成组提交 ARR/CCR，保持死区前50%占空比，不重新使能输出。
 *
 * 2. 帧采集与评分：
 *    扫频每点等待15 ms、采集5 ms，共20 ms；追踪每帧等待10 ms、采集5 ms，共15 ms。
 *    等待从PWM提交后的新时基快照开始；等待期间 ADC、DMA、滤波和保护持续运行。
 *    采集窗口仅接收新发布的 average_mA，通过采样计数去重，不使用 instant_mA。
 *    3次更新按20%/30%/50%加权，4次按10%/20%/30%/40%加权，结果为有符号mA，保留负值。
 *
 * 3. PowerList 完整扫频：
 *    上电及连续确认后的重扫共用入口，先重置列表有效前缀、峰值索引和CSV输出进度。
 *    固定扫描-32到31步，共64点，按频率递增保存；正常测量约1280 ms。
 *    完成后选择本轮最大电流的频率并提交，不沿用上轮峰值，允许整条曲线均为负值。
 *
 * 4. DEBUG与普通模式：
 *    POWER_DEBUG_SCAN_ONLY 保留旧名称：1额外输出每轮64点CSV，0省略曲线输出。
 *    两种模式都持续追踪、扰动和差异不显著后的重扫；DEBUG不再通过DONE退出。
 *    DEBUG保持扫描最大点，CSV结束标记入队后调用统一追踪入口；入队等待不计入运行时长。
 *
 * 5. PowerLocker 运行阶段：
 *    使用扫描最大点、较好的扰动帧或保留的原运行点建立基准，重新开始1500 ms运行。
 *    每80 ms以最近完成帧更新基准：baseline += (frame - baseline) / 4。
 *    80～1440 ms完成18次更新，1500 ms终点补第19次，随即开始扰动。
 *
 * 6. 固定扰动阶段：
 *    依次测量运行基准+1、+2、-1、-2步；四个目标都相对于同一基准，不逐次累计。
 *    每点只测1帧：先保持该扰动频率稳定10 ms，再采集5 ms；共4帧，合计60 ms。
 *
 * 7. 分析与闭环：
 *    直接统计4帧的最大、最小电流，不再等待同频点多帧；每帧差值均相对于运行基准。
 *    hasImprove 表示至少一个扰动帧的差值绝对值严格超过IMPROVE_THRESHOLD，默认60 mA。
 *    最大帧高于基准超过60 mA则采用该帧；否则有帧低于基准超过60 mA就恢复原基准频率。
 *    有明显上升或下降时清零连续计数，选定运行点并重新运行1500 ms。
 *    全部帧的绝对差<=60 mA时连续计数加1：首次恢复原点，再运行1500 ms后复测四点。
 *    仅连续POWER_RESCAN_CONFIRM_COUNT轮均无明显差异才全扫，默认2轮；全扫后计数清零。
 *    不能先挑最接近峰顶的最大帧再判断，避免等高邻点掩盖其他频点的明显下降。
 *    继续锁定时一轮约1560 ms，扰动约占3.85%；重扫额外约1280 ms，异常重采相应延长。
 *
 * 8. 异常与日志：
 *    漏批次、更新数不足或超容量使本帧无效，在同一频率最多重采3次；耗尽后刹车停机。
 *    连续确认仅延后算法全扫，不延迟过压、过流及采样故障保护。
 *    保护触发、输出关闭或PWM提交失败同样进入STOPPED，不清除故障、不自动恢复输出。
 *    全扫仍测满64点，逐点切频及采集入口日志默认关闭；DEBUG在扫完后输出完整Hz,mA曲线。
 *    选中最优点、运行期切频及每轮分析按事件入队，常规电流及状态每3秒入队；LogService负责发送。
 */

#define POWER_MANAGER_IDLE 0U
#define POWER_MANAGER_SCAN 1U
#define POWER_MANAGER_DUMP 2U
// 保留旧状态编号，当前状态机不再进入 DONE。
#define POWER_MANAGER_DONE 3U
#define POWER_MANAGER_TRACK 4U
#define POWER_MANAGER_STOPPED 5U
#define POWER_MANAGER_FAULT_PROTECTION 1U
#define POWER_MANAGER_FAULT_PWM 2U
#define POWER_MANAGER_FAULT_FRAME 3U

// 平台一次读取的采样及输出状态，manager 持有结果，主循环只接受同批次电流和计数。
typedef struct
{
    // 读取时的 1 ms 累计节拍。
    uint32_t now_ms;
    // DMA 实际发布的累计采样数，每批增加 ports.sampleCountStep。
    uint32_t sampleCount;
    // 与 sampleCount 对应的平均电流，单位 mA，保留负值。
    int32_t current_mA;
    // 保护无故障、已有采样且全桥输出仍打开时为 1。
    uint8_t enabled;
} PowerInput;

// 硬件边界仅通过这组平台接口接入，PowerList、PowerLocker 和帧采集器不依赖 BSP。
typedef struct
{
    // 定时器核心计数时钟，初始化后不再修改。
    const uint32_t timerClock_Hz;
    // 一次 DMA 半区发布增加的实际采样数。
    const uint32_t sampleCountStep;
    // 负责读取一致的均值、计数、时基及保护状态，不控制输出。
    void (*const readInput)(PowerInput *input);
    // 同时提交 ARR、CCR；返回 1 表示已接受，0 表示保留原硬件配置。
    uint8_t (*const setPwm)(uint16_t arr, uint16_t ccr);
    // 算法或硬件状态异常时关闭输出，不允许自动恢复。
    void (*const brake)(void);
} PowerPorts;

// 唯一静态业务对象，聚合初扫、追踪和共用帧采集器；仅由主循环 Service 推进。
typedef struct
{
    // 本实例持有的平台接口，静态初始化时绑定。
    PowerPorts ports;
    // 引用日志组件，仅写缓冲，实际发送仍由主循环 LogService 推进。
    Log *const log;
    // 本实例持有的 64 点初扫记录。
    PowerList list;
    // 本实例持有的运行基准和扰动记录。
    PowerLocker locker;
    // 初扫和追踪共用的唯一帧采集器。
    PowerFrame frame;
    // 本次平台输入快照，仅由 readInput 更新。
    PowerInput input;
    // 当前已提交的频率、步数及最近完成帧的电流。
    PowerPoint point;
    // 当前频点连续重采次数，得到有效帧或改频后清零。
    uint32_t frameRetries;
    // 日志缓冲不足时累计未入队的切频事件数，周期状态日志负责报告。
    uint32_t droppedSwitchLogs;
    // 已完整入队的 CSV 记录数，日志缓冲忙时保持原位置。
    uint16_t dumpIndex;
    // CSV 输出阶段：0 头部、1 数据、2 结束标记。
    uint8_t dumpPhase;
    // IDLE、SCAN、DUMP、TRACK 或 STOPPED；DUMP 完成后必须返回 TRACK。
    uint8_t state;
    // 首次停机原因，正常时为 0，不自动清除或恢复输出。
    uint8_t fault;
} PowerManager;

// ============================================================================
// 功率管理初始化，负责建立初扫状态并提交第一个频点。
// ============================================================================
// 必须先完成 BSP 初始化及显式全桥使能，仅上电调用一次；ports 和 log 必须静态绑定。
// 本接口不会使能全桥或清除保护故障，失败时进入 STOPPED 并刹车。
void PowerManager_Init(PowerManager *self);

// ============================================================================
// 功率管理周期服务，负责初扫、紧凑数据入队及持续追踪的非阻塞调度。
// ============================================================================
// 主循环应高频调用，采集窗口内不得连续阻塞到跨过两次 DMA 发布；不允许中断调用。
// 无效帧在原频率重采，超过宏配置次数时停机；DEBUG 仅增加曲线输出，同样持续追踪及重扫。
void PowerManager_Service(PowerManager *self);

// ============================================================================
// 功率状态日志，负责将模式、已提交频率、状态及输出使能写入日志缓冲。
// ============================================================================
// 仅在 BSP 及本实例初始化后由主循环周期调用；不改频、不使能输出、不推进状态机。
void PowerManager_LogStatus(PowerManager *self);

#endif //CH32M_40KHZDRIVER_POWERMANAGER_H
