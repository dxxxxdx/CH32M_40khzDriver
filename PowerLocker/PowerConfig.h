#ifndef CH32M_40KHZDRIVER_POWERCONFIG_H
#define CH32M_40KHZDRIVER_POWERCONFIG_H

// 保留现有宏名：1 为 DEBUG，每次完整扫频输出 CSV；0 不输出曲线。
// 两种模式都持续运行、扰动及分析，局部差异不显著时都会重新扫频，不再只扫一次。
#ifndef POWER_DEBUG_SCAN_ONLY
#define POWER_DEBUG_SCAN_ONLY 1
#endif

// 帧的前段仅等待稳定，后段收集新的 DMA 均值发布；单位 ms。
#define POWER_FRAME_PERIOD_MS 15U
#define POWER_FRAME_SETTLE_MS 10U
#define POWER_FRAME_SAMPLE_MS (POWER_FRAME_PERIOD_MS - POWER_FRAME_SETTLE_MS)
// 目前按 3 或 4 次更新评分；百分比权重按采集时间从早到晚排列，各组和必须为 100。
#define POWER_FRAME_WEIGHT3_FIRST 20
#define POWER_FRAME_WEIGHT3_SECOND 30
#define POWER_FRAME_WEIGHT3_THIRD 50
#define POWER_FRAME_WEIGHT4_FIRST 10
#define POWER_FRAME_WEIGHT4_SECOND 20
#define POWER_FRAME_WEIGHT4_THIRD 30
#define POWER_FRAME_WEIGHT4_FOURTH 40
#define POWER_FRAME_MAX_UPDATES 4U
// 有效窗口漏读或样本不足时，允许在同一频点重新测量的次数。
#define POWER_FRAME_MAX_RETRIES 3U

// 72 MHz、PSC=0 时的 40 kHz 中心配置；+1 步表示频率增加，ARR/CCR 同时递减。
#define POWER_PWM_CENTER_ARR 1799
#define POWER_PWM_CENTER_CCR 900
#define POWER_PWM_ARR_STEP 2
#define POWER_PWM_CCR_STEP 1
// 依次扫描 -32…31，共 64 点；更改起点或数量时，终点自动跟随。
#define POWER_SCAN_FIRST_STEP (-32)
#define POWER_SCAN_POINT_COUNT 64
#define POWER_SCAN_LAST_STEP (POWER_SCAN_FIRST_STEP + POWER_SCAN_POINT_COUNT - 1)
// 初扫单独等待 15 ms，再使用同样的 5 ms 采集窗口；64 点正常约 1280 ms。
#define POWER_SCAN_SETTLE_MS 15U
#define POWER_SCAN_POINT_MS (POWER_SCAN_SETTLE_MS + POWER_FRAME_SAMPLE_MS)
#define POWER_SCAN_BUDGET_MS 3000U

// 切频日志保留选中最优点及运行期扰动；全扫逐点切频和采集入口默认静默。
#define POWER_LOG_PWM_SWITCH 1
#define POWER_LOG_SCAN_SWITCH 0
#define POWER_LOG_SCAN_SAMPLE 0
// 随 3 秒电流日志一起报告当前模式、已提交频率、运行阶段及输出状态。
#define POWER_LOG_STATUS 1
// 每轮输出基准、四点单帧电流、move/keep/retry/rescan判定及连续确认计数。
#define POWER_LOG_ANALYSIS 1
#define POWER_CURRENT_LOG_PERIOD_MS 3000U

// 运行1500 ms后扰动；每80 ms更新基准，末尾不足80 ms时在运行终点补最后一次更新。
// 分母4表示新帧权重1/4；默认18次常规更新加1500 ms处1次，共19次。
#define POWER_RUN_UPDATE_MS 80U
#define POWER_RUN_DURATION_MS 1500U
#define POWER_RUN_FILTER_DIVISOR 4
#define POWER_RUN_UPDATE_COUNT ((POWER_RUN_DURATION_MS + POWER_RUN_UPDATE_MS - 1U) / POWER_RUN_UPDATE_MS)
// 逐帧绝对差门槛，单位 mA；有明显上升则换点，只有下降则保持，全部处于门槛内才完整重扫。
#define IMPROVE_THRESHOLD 60
// 连续多少轮四点扰动均无明显差异才全扫；默认2轮，首次给一次继续运行的机会。
#define POWER_RESCAN_CONFIRM_COUNT 2U
// 四个扰动始终相对于本轮运行基准，不相互累加；每点仅1帧，10 ms稳定加5 ms采集。
#define POWER_PERTURB_PLUS1_STEP 1
#define POWER_PERTURB_PLUS2_STEP 2
#define POWER_PERTURB_MINUS1_STEP (-1)
#define POWER_PERTURB_MINUS2_STEP (-2)
#define POWER_PERTURB_STATE_COUNT 4U
#define POWER_PERTURB_FRAMES 1U
#define POWER_PERTURB_POINT_COUNT (POWER_PERTURB_STATE_COUNT * POWER_PERTURB_FRAMES)

#if POWER_DEBUG_SCAN_ONLY != 0 && POWER_DEBUG_SCAN_ONLY != 1
#error "POWER_DEBUG_SCAN_ONLY must be 0 or 1"
#endif
#if POWER_FRAME_PERIOD_MS <= POWER_FRAME_SETTLE_MS
#error "Power frame must include a nonempty sampling window"
#endif
#if POWER_FRAME_MAX_UPDATES != 4U
#error "Power frame scoring currently supports three or four updates"
#endif
#if POWER_FRAME_WEIGHT3_FIRST < 0 || POWER_FRAME_WEIGHT3_SECOND < 0 || POWER_FRAME_WEIGHT3_THIRD < 0 || \
    POWER_FRAME_WEIGHT3_FIRST + POWER_FRAME_WEIGHT3_SECOND + POWER_FRAME_WEIGHT3_THIRD != 100
#error "Three-update weights must be nonnegative and sum to 100"
#endif
#if POWER_FRAME_WEIGHT4_FIRST < 0 || POWER_FRAME_WEIGHT4_SECOND < 0 || \
    POWER_FRAME_WEIGHT4_THIRD < 0 || POWER_FRAME_WEIGHT4_FOURTH < 0 || \
    POWER_FRAME_WEIGHT4_FIRST + POWER_FRAME_WEIGHT4_SECOND + POWER_FRAME_WEIGHT4_THIRD + POWER_FRAME_WEIGHT4_FOURTH != 100
#error "Four-update weights must be nonnegative and sum to 100"
#endif
#if POWER_PWM_CENTER_ARR < 1 || POWER_PWM_CENTER_ARR > 65535 || \
    POWER_PWM_CENTER_CCR < 1 || POWER_PWM_CENTER_CCR > POWER_PWM_CENTER_ARR || \
    POWER_PWM_ARR_STEP < 1 || POWER_PWM_CCR_STEP < 1
#error "Invalid center PWM configuration or step size"
#endif
#if POWER_PWM_CENTER_ARR + 1 != 2 * POWER_PWM_CENTER_CCR || POWER_PWM_ARR_STEP != 2 * POWER_PWM_CCR_STEP
#error "Center PWM and step sizes must preserve 50 percent duty"
#endif
#if POWER_SCAN_POINT_COUNT < 1 || POWER_SCAN_POINT_COUNT > 65535
#error "Power scan count must fit uint16_t"
#endif
#if POWER_SCAN_SETTLE_MS == 0 || POWER_SCAN_POINT_MS * POWER_SCAN_POINT_COUNT > POWER_SCAN_BUDGET_MS
#error "Configured scan must fit its total time budget"
#endif
#if (POWER_LOG_PWM_SWITCH != 0 && POWER_LOG_PWM_SWITCH != 1) || \
    (POWER_LOG_SCAN_SWITCH != 0 && POWER_LOG_SCAN_SWITCH != 1) || \
    (POWER_LOG_SCAN_SAMPLE != 0 && POWER_LOG_SCAN_SAMPLE != 1) || \
    (POWER_LOG_STATUS != 0 && POWER_LOG_STATUS != 1) || \
    (POWER_LOG_ANALYSIS != 0 && POWER_LOG_ANALYSIS != 1) || POWER_CURRENT_LOG_PERIOD_MS == 0
#error "Invalid power logging configuration"
#endif
#if POWER_RUN_UPDATE_MS == 0 || POWER_RUN_DURATION_MS == 0 || POWER_RUN_FILTER_DIVISOR < 1
#error "Run duration, update interval and filter divisor must be positive"
#endif
#if IMPROVE_THRESHOLD < 0 || IMPROVE_THRESHOLD > 2147483647
#error "IMPROVE_THRESHOLD must fit a nonnegative int32_t current in mA"
#endif
#if POWER_RESCAN_CONFIRM_COUNT < 1U || POWER_RESCAN_CONFIRM_COUNT > 255U
#error "Rescan confirmation count must fit a positive uint8_t"
#endif
#if POWER_PERTURB_STATE_COUNT != 4U || POWER_PERTURB_FRAMES < 1 || POWER_PERTURB_POINT_COUNT > 65535U
#error "Invalid perturbation frame allocation"
#endif

#endif // CH32M_40KHZDRIVER_POWERCONFIG_H
