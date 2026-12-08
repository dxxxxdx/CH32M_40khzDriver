#include "BSP_GateDriver.h"
#include "BSP_AnalogDevice/BSP_CurrentDetect.h"
#include "BSP_AnalogDevice/BSP_SourceVoltageDetect.h"
#include "BSP_PD.h"
#include "ch32m030.h"
#include "log_ch32.h"

// 时钟和目标死区均为编译期常量；64 位仅用于常量折叠，避免 ns*Hz 的 32 位溢出。
#define GATE_DRIVER_DEAD_TIME_TICKS \
    ((BSP_GATE_DRIVER_DEAD_TIME_NS * 1ULL * SystemCoreClock + 999999999ULL) / 1000000000ULL)

// 本板固定死区落在 DTG 的线性编码段；修改宏超出此段时必须重新选择编码。
#if GATE_DRIVER_DEAD_TIME_TICKS == 0U || GATE_DRIVER_DEAD_TIME_TICKS > 127U
#error "GateDriver dead time must fit the linear DTG range (1..127 ticks)"
#endif

#define GATE_DRIVER_CHANNEL_ENABLE (TIM_CC2E | TIM_CC2NE | TIM_CC3E | TIM_CC3NE)
#define GATE_DRIVER_IRQ_MASK 0x88U

// PB8/PB9 为未使用的半桥 0，连同半桥 1、2 先配置为普通推挽低电平。
#define GATE_DRIVER_GPIO_PINS (GPIO_Pin_8 | GPIO_Pin_9 | GPIO_Pin_10 | \
                              GPIO_Pin_11 | GPIO_Pin_12 | GPIO_Pin_13)
#define GATE_DRIVER_GPIO_MODE (GPIO_CFGHR_MODE8 | GPIO_CFGHR_MODE9 | GPIO_CFGHR_MODE10 | \
                              GPIO_CFGHR_MODE11 | GPIO_CFGHR_MODE12 | GPIO_CFGHR_MODE13)
#define GATE_DRIVER_GPIO_CNF (GPIO_CFGHR_CNF8 | GPIO_CFGHR_CNF9 | GPIO_CFGHR_CNF10 | \
                             GPIO_CFGHR_CNF11 | GPIO_CFGHR_CNF12 | GPIO_CFGHR_CNF13)

// ============================================================================
// 全桥栅极驱动初始化，负责一起准备预驱供电、门极 IO 和 TIM1 互补 PWM。
// ============================================================================
// 1. 开启时钟，将半桥 0、1、2 的六个门极保持普通推挽低电平，复位独占的 TIM1。
// 2. 保持预驱 5 V 供电档，选择 TIM1 默认映射及半桥 1、2 的自举二极管通路。
// 3. 配置左右桥逻辑反相的互补 PWM、固定死区和低电平空闲状态，禁止自动恢复输出。
// 4. 分发给 BSP_GateDriver_Commit 提交初值，装载后切换门极复用并启动计数，保持 MOE=0。
// 仅上电调用一次；参数不合法时保持输出关闭、计数停止，并记录错误。
void BSP_GateDriver_Init(void)
{
    // 1. 开启时钟，先以普通 GPIO 驱动低电平；不复位共享的 GPIOB 或 AFIO。
    RCC->PB2PCENR |= RCC_IOPBEN | RCC_AFIOEN | RCC_TIM1EN;
    (void)RCC->PB2PCENR;
    GPIOB->BCR = GATE_DRIVER_GPIO_PINS;
    GPIOB->CFGHR = (GPIOB->CFGHR & ~(GATE_DRIVER_GPIO_MODE | GATE_DRIVER_GPIO_CNF)) |
                   GATE_DRIVER_GPIO_MODE;
    RCC->PB2PRSTR |= RCC_TIM1RST;
    RCC->PB2PRSTR &= ~RCC_TIM1RST;

    // 2. VDD8 保持默认 5 V 档以兼容 PD 回退；保留 FLASH_CTLR2 的其他位，不执行 Flash 编程。
    FLASH->CTLR2 = (uint8_t)((FLASH->CTLR2 & (uint8_t)~FLASH_CTLR2_VDD8_SEL) | PWR_VDD8_SEL_5V);
    // 仅修改 TIM1 映射和所用自举通路，保留日志串口、晶振及 CC 调试口的配置。
    AFIO->PCFR1 = (AFIO->PCFR1 & ~AFIO_PCFR1_TIM1_REMAP) |
                  AFIO_PCFR1_HO_DIO_EN1_REMAP | AFIO_PCFR1_HO_DIO_EN2_REMAP;

    // 3. CH2 为 PWM1，CH3 为 PWM2；极性均为高有效，互补输出由死区发生器生成。
    TIM1->CTLR1 = TIM_ARPE;
    TIM1->CTLR2 = 0U;
    TIM1->SMCFGR = 0U;
    TIM1->DMAINTENR = 0U;
    TIM1->PSC = 0U;
    TIM1->RPTCR = 0U;
    TIM1->CHCTLR1 = TIM_OC2PE | TIM_OC2M_1 | TIM_OC2M_2;
    TIM1->CHCTLR2 = TIM_OC3PE | TIM_OC3M;
    TIM1->CCER = GATE_DRIVER_CHANNEL_ENABLE;
    // OIS2/OIS2N/OIS3/OIS3N=0，OSSI 保证 MOE 清零后仍由预驱主动输出低电平。
    // AOE/BKE/LOCK 均为 0；刹车后只能通过显式使能接口恢复。
    TIM1->BDTR = (uint16_t)(TIM_OSSI | TIM_OSSR | GATE_DRIVER_DEAD_TIME_TICKS);

    // 4. 初值先经同一个提交入口检查；此时计数尚未启动，允许用 UG 完成首次装载。
    if(BSP_GateDriver_Commit() != BSP_GATE_DRIVER_COMMIT_OK)
    {
        LOG("[GATE] invalid startup ARR/CCR, outputs disabled\r\n");
        return;
    }
    TIM1->SWEVGR = TIM_UG;
    TIM1->INTFR = 0U;
    // PB10..PB13 切为复用推挽；PB8/PB9 继续作为普通推挽低电平，半桥 0 不参与输出。
    GPIOB->CFGHR |= GPIO_CFGHR_CNF10_1 | GPIO_CFGHR_CNF11_1 |
                    GPIO_CFGHR_CNF12_1 | GPIO_CFGHR_CNF13_1;
    TIM1->CTLR1 |= TIM_CEN;

    LOG("[GATE] TIM1 ARR=");
    LOG_U32(g_GateDriverConfig.arr);
    LOG(" CCR=");
    LOG_U32(g_GateDriverConfig.ccr);
    LOG(" DTG=");
    LOG_HEX8(GATE_DRIVER_DEAD_TIME_TICKS);
    LOG(" VDD8=5V, outputs disabled\r\n");
}

// ============================================================================
// 全桥时序提交，负责一起提交待配置的 ARR 和两路 CCR，不改变输出开关。
// ============================================================================
// 1. 读取主循环维护的配置快照，检查两段脉宽均大于固定死区。
// 2. 用 UDIS 暂停更新事件，写入三个预装载寄存器，再允许自然更新统一装载。
// 不写 BDTR、CCER 或 UG，保护中断可随时刹车，提交不会恢复已关闭的输出。
uint8_t BSP_GateDriver_Commit(void)
{
    // 1. 先检查再写寄存器；arr+1 使用 32 位运算，允许 ARR=65535 的完整周期。
    const uint32_t arr = g_GateDriverConfig.arr;
    const uint32_t ccr = g_GateDriverConfig.ccr;
    if(ccr > arr || ccr <= (uint32_t)GATE_DRIVER_DEAD_TIME_TICKS ||
       arr + 1U - ccr <= (uint32_t)GATE_DRIVER_DEAD_TIME_TICKS)
        return BSP_GATE_DRIVER_COMMIT_INVALID_CONFIG;

    // 2. UDIS 不停止计数；即使跨过溢出点，也不会将新旧参数混合装载。
    TIM1->CTLR1 |= TIM_UDIS;
    TIM1->ATRLR = (uint16_t)arr;
    TIM1->CH2CVR = ccr;
    TIM1->CH3CVR = ccr;
    TIM1->CTLR1 &= (uint16_t)~TIM_UDIS;
    return BSP_GATE_DRIVER_COMMIT_OK;
}

// ============================================================================
// 全桥故障刹车，负责撤销 TIM1 的 PWM 输出并禁止自动恢复。
// ============================================================================
// TIM1 时钟已开启时清除 MOE/AOE；尚未初始化时不访问未开时钟的 TIM1。
// 可以在保护中断中调用；输出的关断电平必须由 PWM 初始化预先配置。
void BSP_GateDriver_Brake(void)
{
    if((RCC->PB2PCENR & RCC_TIM1EN) != 0U)
        TIM1->BDTR &= (uint16_t)~(TIM_MOE | TIM_AOE);
}

// ============================================================================
// 全桥输出使能读取，负责返回 TIM1 主输出和四个所用通道的硬件使能快照。
// ============================================================================
// 不维护软件使能影子，保护中断清除 MOE 后，读取结果自然变为 0。
uint8_t BSP_GetGateDriverEnabled(void)
{
    const uint16_t channels = TIM1->CCER;
    const uint16_t outputs = TIM1->BDTR;
    return ((channels & GATE_DRIVER_CHANNEL_ENABLE) == GATE_DRIVER_CHANNEL_ENABLE &&
            (outputs & TIM_MOE) != 0U) ? 1U : 0U;
}

// ============================================================================
// 全桥输出使能设置，负责在故障检查通过后显式打开输出，或分发刹车关闭输出。
// ============================================================================
// 1. 关闭请求直接分发给 BSP_GateDriver_Brake。
// 2. 保存并屏蔽全局中断，检查计数、采样和故障状态，再设置 MOE；不允许 AOE。
// 3. 恢复进入函数前的中断使能位，避免无条件打开调用方已关闭的全局中断。
// 临界区只覆盖非阻塞状态检查及主输出写入；不改 ARR/CCR、不清除故障。
void BSP_SetGateDriverEnabled(uint8_t enabled)
{
    // 1. 关闭路径不需要屏蔽中断，其他保护中断也只会继续清除 MOE/AOE。
    if(enabled == 0U)
    {
        BSP_GateDriver_Brake();
        return;
    }

    // 2. 从标准 mstatus 读取原状态，再用 WCH __disable_irq 的 CSR 镜像关闭中断。
    uint32_t irqState;
    __asm volatile("csrr %0, mstatus\n\tcsrc 0x800, %1\n\tfence.i"
                   : "=&r"(irqState) : "r"(GATE_DRIVER_IRQ_MASK) : "memory");
    const int32_t current_mA = BSP_GetCurrentAverage_mA();
    if(BSP_GetPDStartupReady() != 0U &&
       (TIM1->CTLR1 & TIM_CEN) != 0U && BSP_GetCurrentSampleCount() != 0U &&
       current_mA <= BSP_CURRENT_LIMIT_MA && BSP_GetSourceVoltageFault() == 0U &&
       BSP_GetCurrentFault_mA() == 0 && BSP_GetCurrentSamplingFault() == 0U &&
       (ADC1->STATR & ADC_AWD) == 0U)
    {
        TIM1->BDTR = (uint16_t)((TIM1->BDTR & (uint16_t)~TIM_AOE) | TIM_MOE);
    }
    else
    {
        BSP_GateDriver_Brake();
    }

    // 3. 仅恢复原有中断位；故障中断不会在检查与 MOE 写入之间插入。
    __asm volatile("csrs 0x800, %0" : : "r"(irqState & GATE_DRIVER_IRQ_MASK) : "memory");
}

// 本板唯一的待提交时序配置；主循环拥有写入权，保护中断不访问此对象。
BSP_GateDriverConfig g_GateDriverConfig = BSP_GATE_DRIVER_CONFIG_INITIALIZER;
