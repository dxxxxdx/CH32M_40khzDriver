#include "BSP_PD.h"
#include "BSP_Clock.h"
#include "BSP_AnalogDevice/BSP_SourceVoltageDetect.h"
#include "log_ch32.h"

#define PD_REVISION_20 (1U << 6)
#define PD_HEADER_SOURCE (1U << 8)
#define PD_INVALID_ID 0xFFU
#define PD_SOURCE_WAIT_MS 2500U
// 在规范区间内取中间值，为 1 ms 时基的量化误差和处理延迟留出余量。
// tSenderResponse 为 24～30 ms，tPSTransition 为 450～550 ms。
#define PD_RESPONSE_WAIT_MS 27U
#define PD_POWER_WAIT_MS 500U
#define PD_MAX_CURRENT_10MA 300U
#define PD_FIXED_VOLTAGE_COUNT 3U
#define PD_SINK_REQUEST_WAIT_MS 100U
#define PD_TX_OK 0U
#define PD_TX_BUS_BUSY 1U
#define PD_TX_PHY_TIMEOUT 2U
#define PD_TX_ACK_TIMEOUT 3U
#define PD_TX_PEER_RESET 4U
// RM 的 ISINKEN 为 bit10；厂商 PWR_CTLR_ISINKEN 宏错误地使用 bit8。
#define PD_ISINK_ENABLE (1U << 10)

// Sink_Capabilities按电压递增排列；上电选择从末尾向前尝试，默认20 → 9 → 5 V。
static const uint32_t sinkVoltages_mV[PD_FIXED_VOLTAGE_COUNT] =
{
    BSP_PD_DEFAULT_VOLTAGE * 1000U,
    BSP_PD_FALLBACK_VOLTAGE * 1000U,
    WANTED_VOLTAGE * 1000U
};

// USBPD DMA 只有地址低 12 位有效；链接脚本将本区限制在 SRAM 前 4 KiB。
// 接收区覆盖硬件最大报文，避免异常长度先破坏内存再被软件丢弃。
typedef struct
{
    // 外设借用的原始接收区，包含报头、数据及 CRC32。
    volatile uint8_t receive[516];
    // 外设借用的普通发送区，包含报头和最多七个数据对象。
    uint8_t transmit[32];
    // 外设借用的 GoodCRC 报头区，与普通发送区分开。
    uint8_t acknowledge[4];
} PDBuffers;

typedef struct
{
    // 已校验的消息报头。
    uint16_t header;
    // 本消息的数据对象数量，范围为 0～7。
    uint8_t count;
    // 本消息持有的数据对象字节，不含 CRC。
    uint8_t data[28];
} PDMessage;

// 本板唯一协议上下文；上电阶段由阻塞入口维护，返回后仅由 USBPD1 中断维护。
typedef struct
{
    // 待交给协议处理的消息，最多容纳两个完整普通消息。
    PDMessage messages[2];
    // 最近一次电源能力中的全部原始 PDO，包含未选择的 APDO。
    uint32_t sourcePDO[7];
    // 最近一次能力列表中的 PDO 数量。
    uint8_t sourceCount;
    // 消息队列最早一项的位置。
    uint8_t messageRead;
    // 消息队列当前已占用项数。
    uint8_t messageCount;
    // 下一次普通发送使用的 MessageID，收到匹配 GoodCRC 后递增。
    uint8_t transmitId;
    // 最近一次交给协议处理的接收 MessageID，用于丢弃重复投递。
    uint8_t receiveId;
    // 最近收到的有效 GoodCRC 对应的 MessageID。
    uint8_t acknowledgeId;
    // 最近一次普通发送结果，仅由 sendMessage 维护，启动日志负责读取。
    uint8_t transmitResult;
    // 最近一次普通发送实际启动 PHY 的次数，不包含 GoodCRC 应答。
    uint8_t transmitAttempts;
    // 最近收到的 SOP 普通帧原始报头，包含被校验拒绝的帧。
    uint16_t lastReceiveHeader;
    // 当前普通发送等待期间检测到的接收 CRC 错误数。
    uint16_t receiveCRCErrors;
    // 本次 Request 是否收到 Accept，仅由控制消息维护。
    uint8_t accepted;
    // 本次 Request 是否收到 PS_RDY，仅在 Accept 之后置位。
    uint8_t powerReady;
    // 请求被拒绝、要求等待或协议被复位的标志。
    uint8_t requestFailed;
    // 已检测到的 Hard Reset 标志，由消息处理归还为 0。
    uint8_t resetReceived;
    // 后台是否需要对新能力列表重申相同电压的 Request。
    uint8_t requestPending;
    // 当前请求是否正在等待 Accept/PS_RDY。
    uint8_t requestActive;
    // 最近处理的控制消息类型，仅用于启动日志；0xFF 表示硬复位。
    uint8_t lastControl;
    // 上电实测是否确认稳定；全部档位失败时保持0，后续协议不能自动解除。
    uint8_t startupReady;
    // 入口返回时锁定的目标，单位 mV；全部失败仍为5 V，确认结果另由startupReady表示。
    uint32_t lockedVoltage_mV;
} PDContext;

static PDBuffers pdBuffers __attribute__((section(".bss.pd_dma"), aligned(4)));
static PDContext pd;

void USBPD1_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));

// ============================================================================
// 微秒时间读取，负责组合已有 1 ms 时基与 SysTick 当前计数，不改写时基。
// ============================================================================
// 两次节拍读取一致后返回快照；PD 中断优先级必须低于 SysTick。
static uint32_t nowUs(void)
{
    uint32_t tick;
    uint32_t count;
    do
    {
        tick = Systick_1ms;
        count = SysTick->CNT;
    } while(tick != Systick_1ms);
    return tick * 1000U + count / (SystemCoreClock / 1000000U);
}

// ============================================================================
// 帧间隔等待，负责从完整帧接收标志的观察时刻计时，不重配 SysTick。
// ============================================================================
// CRC 校验和消息复制的耗时应当包含在间隔内，不在处理完成后额外叠加延时。
static void waitSinceUs(uint32_t start, uint32_t duration)
{
    while((uint32_t)(nowUs() - start) < duration)
    {
    }
}

// ============================================================================
// 小端数据读取，负责从已校验长度的消息中取得一个 32 位对象。
// ============================================================================
static uint32_t readWord(const volatile uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

// ============================================================================
// CRC32 校验，负责核对普通 PD 消息，拒绝错误帧后再交给协议处理。
// ============================================================================
// 输入最多 30 字节，使用 USB PD 的反射 CRC32 多项式，初值及最终异或均为全 1。
static uint32_t messageCRC(const volatile uint8_t *data, uint8_t length)
{
    uint32_t crc = 0xFFFFFFFFU;
    for(uint8_t index = 0U; index < length; ++index)
    {
        crc ^= data[index];
        for(uint8_t bit = 0U; bit < 8U; ++bit)
        {
            crc = (crc >> 1) ^ ((0U - (crc & 1U)) & 0xEDB88320U);
        }
    }
    return ~crc;
}

// ============================================================================
// PHY 接收准备，负责归还发送区并重新借用原始接收区。
// ============================================================================
// BMC 参数由当前 HCLK 计算：72 MHz 时发送为 119，接收为 179。
static void receiveMode(void)
{
    USBPD1->PORT_CC1 &= (uint8_t)~CC_LVE;
    USBPD1->PORT_CC2 &= (uint8_t)~CC_LVE;
    USBPD1->CONTROL = 0U;
    USBPD1->CONFIG |= PD_ALL_CLR;
    USBPD1->CONFIG &= (uint16_t)~PD_ALL_CLR;
    USBPD1->DMA = (uint32_t)pdBuffers.receive;
    USBPD1->BMC_CLK_CNT = SystemCoreClock / 400000U - 1U;
    __asm volatile("fence rw, rw" ::: "memory");
    USBPD1->CONTROL = BMC_START;
}

// ============================================================================
// PHY 阻塞发送，负责发送一个 SOP 消息并在结束或超时后恢复接收。
// ============================================================================
// 仅借用静态发送区；2 ms 内未出现发送完成则停止该次收发，返回 0。
static uint8_t transmitPacket(const uint8_t *data, uint8_t length)
{
    USBPD1->CONTROL = 0U;
    USBPD1->STATUS = IF_TX_END;
    if((USBPD1->CONFIG & CC_SEL) != 0U) USBPD1->PORT_CC2 |= CC_LVE;
    else USBPD1->PORT_CC1 |= CC_LVE;
    USBPD1->BMC_CLK_CNT = SystemCoreClock / 600000U - 1U;
    USBPD1->DMA = (uint32_t)data;
    USBPD1->TX_SEL = UPD_SOP0;
    USBPD1->BMC_TX_SZ = length;
    // 按 EVT 顺序分两次写入，先切换发送模式，再单独置位启动信号。
    USBPD1->CONTROL = PD_TX_EN;
    __asm volatile("fence rw, rw" ::: "memory");
    USBPD1->CONTROL |= BMC_START;
    const uint32_t start = nowUs();
    while((USBPD1->STATUS & IF_TX_END) == 0U)
    {
        if((uint32_t)(nowUs() - start) >= 2000U)
        {
            receiveMode();
            return 0U;
        }
    }
    receiveMode();
    return 1U;
}

// ============================================================================
// 原始接收处理，负责校验帧、回复 GoodCRC、抑制重复消息并投递小队列。
// ============================================================================
// 1. 处理复位及收发错误。
// 2. 严格检查 SOP、长度、报头及 CRC，GoodCRC 仅记录对应 MessageID。
// 3. 对普通消息回复 GoodCRC，并仅将新消息投递一次。
static void pollReceive(void)
{
    if((USBPD1->CONFIG & PD_DMA_EN) == 0U) return;
    // 1. 处理复位及收发错误。
    const uint8_t flags = USBPD1->STATUS;
    if((flags & IF_RX_RESET) != 0U)
    {
        if((flags & BMC_AUX_Mask) == BMC_AUX_SOP1_HRST) pd.resetReceived = 1U;
        receiveMode();
        return;
    }
    if((flags & BUF_ERR) != 0U)
    {
        receiveMode();
        return;
    }
    if((flags & IF_RX_ACT) == 0U) return;
    const uint32_t receiveObservedUs = nowUs();

    // 2. 严格检查 SOP、长度、报头及 CRC，GoodCRC 仅记录对应 MessageID。
    const uint16_t length = USBPD1->BMC_BYTE_CNT;
    if((flags & BMC_AUX_Mask) != BMC_AUX_SOP0 || length < 6U || length > 34U)
    {
        receiveMode();
        return;
    }
    const uint16_t header = (uint16_t)pdBuffers.receive[0] |
                            ((uint16_t)pdBuffers.receive[1] << 8);
    pd.lastReceiveHeader = header;
    const uint8_t count = (header >> 12) & 7U;
    const uint8_t type = header & 0x1FU;
    const uint8_t id = (header >> 9) & 7U;
    if((header & 0x8000U) != 0U || (header & PD_HEADER_SOURCE) == 0U ||
       (header & 0xC0U) == 0U || (header & 0xC0U) == 0xC0U ||
       length != 6U + 4U * count)
    {
        receiveMode();
        return;
    }
    if(messageCRC(pdBuffers.receive, length - 4U) != readWord(&pdBuffers.receive[length - 4U]))
    {
        ++pd.receiveCRCErrors;
        receiveMode();
        return;
    }
    if(count == 0U && type == DEF_TYPE_GOODCRC)
    {
        pd.acknowledgeId = id;
        receiveMode();
        return;
    }

    // 3. 对普通消息回复 GoodCRC，并仅将新消息投递一次。
    const uint8_t duplicate = (id == pd.receiveId) && !(count == 0U && type == DEF_TYPE_SOFT_RESET);
    if(duplicate == 0U && pd.messageCount == 2U)
    {
        // 队列满时不确认接收，交给电源重试，不确认后再静默丢消息。
        receiveMode();
        return;
    }
    if(duplicate == 0U)
    {
        PDMessage *const message = &pd.messages[(pd.messageRead + pd.messageCount) & 1U];
        message->header = header;
        message->count = count;
        for(uint8_t index = 0U; index < 4U * count; ++index)
            message->data[index] = pdBuffers.receive[2U + index];
        ++pd.messageCount;
        pd.receiveId = id;
    }
    const uint16_t ack = PD_REVISION_20 | DEF_TYPE_GOODCRC | ((uint16_t)id << 9);
    pdBuffers.acknowledge[0] = ack;
    pdBuffers.acknowledge[1] = ack >> 8;
    // 规范要求帧间隔至少 25 us；30 us 从收包标志算起，保留 195 us 应答上限的余量。
    waitSinceUs(receiveObservedUs, 30U);
    (void)transmitPacket(pdBuffers.acknowledge, 2U);
}

// ============================================================================
// 普通消息阻塞发送，负责等待总线间隔、重试及匹配 GoodCRC。
// ============================================================================
// 最多发送四次同一 MessageID，只有收到本次对应的 GoodCRC 才递增发送序号。
static uint8_t sendMessage(uint8_t type, const uint32_t *data, uint8_t count)
{
    pd.transmitAttempts = 0U;
    pd.transmitResult = PD_TX_ACK_TIMEOUT;
    pd.receiveCRCErrors = 0U;
    pd.lastReceiveHeader = 0U;
    const uint16_t header = PD_REVISION_20 | type | ((uint16_t)pd.transmitId << 9) |
                            ((uint16_t)count << 12);
    pdBuffers.transmit[0] = header;
    pdBuffers.transmit[1] = header >> 8;
    for(uint8_t index = 0U; index < count; ++index)
    {
        const uint32_t word = data[index];
        for(uint8_t byte = 0U; byte < 4U; ++byte)
            pdBuffers.transmit[2U + 4U * index + byte] = word >> (8U * byte);
    }
    for(uint8_t attempt = 0U; attempt < 4U; ++attempt)
    {
        // RX_STATE 仅表示接收解码阶段，不能用非零值判定 CC 正在传输。
        // 仅由实际接收 bit/字节/完整帧维护活动时间，连续静默 30 us 后发送。
        // PD2.0 要求帧间隔至少 25 us；保持原有 3 ms 上限以便报告持续干扰。
        const uint32_t idleStart = nowUs();
        uint32_t idleSince = idleStart;
        while((uint32_t)(nowUs() - idleSince) < 30U)
        {
            const uint8_t flags = USBPD1->STATUS;
            if((flags & (IF_RX_BIT | IF_RX_BYTE | IF_RX_ACT | IF_RX_RESET | BUF_ERR)) != 0U)
            {
                // 仅写 1 清除活动标志，不误清完整帧、复位或错误标志。
                USBPD1->STATUS = flags & (IF_RX_BIT | IF_RX_BYTE);
                pollReceive();
                idleSince = nowUs();
            }
            if(pd.resetReceived != 0U)
            {
                pd.transmitResult = PD_TX_PEER_RESET;
                return 0U;
            }
            if((uint32_t)(nowUs() - idleStart) >= 3000U)
            {
                pd.transmitResult = PD_TX_BUS_BUSY;
                return 0U;
            }
        }
        pd.acknowledgeId = PD_INVALID_ID;
        ++pd.transmitAttempts;
        if(transmitPacket(pdBuffers.transmit, 2U + 4U * count) == 0U)
        {
            pd.transmitResult = PD_TX_PHY_TIMEOUT;
            continue;
        }
        pd.transmitResult = PD_TX_ACK_TIMEOUT;
        const uint32_t start = nowUs();
        // tReceive 为 0.9～1.1 ms，取 1 ms，避免把软件开销叠加到规范上限。
        while((uint32_t)(nowUs() - start) < 1000U)
        {
            pollReceive();
            if(pd.acknowledgeId == pd.transmitId)
            {
                pd.transmitId = (pd.transmitId + 1U) & 7U;
                pd.transmitResult = PD_TX_OK;
                return 1U;
            }
            if(pd.resetReceived != 0U)
            {
                pd.transmitResult = PD_TX_PEER_RESET;
                return 0U;
            }
        }
    }
    return 0U;
}

// ============================================================================
// 固定档位请求提交，负责从完整能力表找出目标电压并构造 RDO。
// ============================================================================
// 跳过 Battery、Variable 和 APDO；请求电流取电源能力与 3 A 中较小者。
static uint8_t requestVoltage(uint32_t target_mV)
{
    pd.requestActive = 0U;
    for(uint8_t index = 0U; index < pd.sourceCount; ++index)
    {
        const uint32_t pdo = pd.sourcePDO[index];
        if((pdo >> 30) != 0U || ((pdo >> 10) & 0x3FFU) * 50U != target_mV) continue;
        uint32_t current = pdo & 0x3FFU;
        if(current == 0U) continue;
        if(current > PD_MAX_CURRENT_10MA) current = PD_MAX_CURRENT_10MA;
        // 固定电压 RDO：对象序号、禁止 USB 挂起、工作电流和最大工作电流。
        const uint32_t request = ((uint32_t)(index + 1U) << 28) | (1U << 24) |
                                  (current << 10) | current;
        pd.accepted = 0U;
        pd.powerReady = 0U;
        pd.requestFailed = 0U;
        pd.requestActive = 1U;
        return sendMessage(DEF_TYPE_REQUEST, &request, 1U);
    }
    return 0U;
}

// ============================================================================
// 消息分发，负责保存能力、维护请求结果并回复必要的控制消息。
// ============================================================================
// 上电阶段仅由阻塞入口调用；返回后在 PD 中断中只重申已锁定的同一固定电压。
static void processMessages(void)
{
    if(pd.resetReceived != 0U)
    {
        pd.resetReceived = 0U;
        pd.transmitId = 0U;
        pd.receiveId = PD_INVALID_ID;
        pd.acknowledgeId = PD_INVALID_ID;
        pd.messageCount = 0U;
        pd.sourceCount = 0U;
        pd.accepted = 0U;
        pd.powerReady = 0U;
        pd.requestFailed = 1U;
        pd.requestActive = 0U;
        pd.lastControl = 0xFFU;
    }
    // 一次最多处理队列容量，避免源端持续发包使本次中断无限延长。
    for(uint8_t processed = 0U; processed < 2U && pd.messageCount != 0U; ++processed)
    {
        // 借用静态队列项；先消费后再发送，给发送期间收到的新消息留出位置。
        // message 的小副本只在当前调用使用，发送期间不会借用此副本。
        const PDMessage message = pd.messages[pd.messageRead];
        pd.messageRead ^= 1U;
        --pd.messageCount;
        const uint8_t type = message.header & 0x1FU;
        if(message.count != 0U)
        {
            if(type == DEF_TYPE_SRC_CAP)
            {
                // 第一个 PDO 必须是有非零电流能力的固定 5 V，随后才接受整张能力表。
                const uint32_t first = readWord(message.data);
                if((first >> 30) != 0U || ((first >> 10) & 0x3FFU) != 100U ||
                   (first & 0x3FFU) == 0U) continue;
                for(uint8_t index = 0U; index < message.count; ++index)
                    pd.sourcePDO[index] = readWord(&message.data[4U * index]);
                pd.sourceCount = message.count;
                if(pd.lockedVoltage_mV != 0U) pd.requestPending = 1U;
            }
            // 本实现协商 PD2.0；不扩展可选数据消息或动态供电协议。
            continue;
        }
        pd.lastControl = type;
        switch(type)
        {
            case DEF_TYPE_ACCEPT:
                if(pd.requestActive != 0U) pd.accepted = 1U;
                break;
            case DEF_TYPE_PS_RDY:
                if(pd.requestActive != 0U && pd.accepted != 0U)
                {
                    pd.powerReady = 1U;
                    pd.requestActive = 0U;
                }
                break;
            case DEF_TYPE_REJECT:
            case DEF_TYPE_WAIT:
                pd.requestFailed = 1U;
                pd.requestActive = 0U;
                break;
            case DEF_TYPE_GET_SNK_CAP:
            {
                // 仅说明本板支持的固定输入电压，不设置双角色和 USB 数据能力。
                uint32_t capabilities[PD_FIXED_VOLTAGE_COUNT];
                for(uint8_t index = 0U; index < PD_FIXED_VOLTAGE_COUNT; ++index)
                    capabilities[index] = ((sinkVoltages_mV[index] / 50U) << 10) | PD_MAX_CURRENT_10MA;
                (void)sendMessage(DEF_TYPE_SNK_CAP, capabilities, PD_FIXED_VOLTAGE_COUNT);
                break;
            }
            case DEF_TYPE_SOFT_RESET:
                pd.transmitId = 0U;
                pd.receiveId = PD_INVALID_ID;
                pd.acknowledgeId = PD_INVALID_ID;
                pd.sourceCount = 0U;
                pd.accepted = 0U;
                pd.powerReady = 0U;
                pd.requestFailed = 1U;
                pd.requestActive = 0U;
                (void)sendMessage(DEF_TYPE_ACCEPT, 0, 0U);
                break;
            case DEF_TYPE_DR_SWAP:
            case DEF_TYPE_PR_SWAP:
            case DEF_TYPE_VCONN_SWAP:
            case DEF_TYPE_GET_SRC_CAP:
                (void)sendMessage(DEF_TYPE_REJECT, 0, 0U);
                break;
            default:
                break;
        }
    }
}

// ============================================================================
// 上电协议推进，负责收包和消息分发，并允许日志服务提交已缓冲的启动日志。
// ============================================================================
// 仅在主循环上下文调用，PD 中断使用不含日志调用的收包和分发函数。
static void pollStartup(void)
{
    pollReceive();
    processMessages();
    LogService(&g_Log);
}

// ============================================================================
// 固定电压阻塞协商，负责提交 Request 并等待 Accept 及 PS_RDY。
// ============================================================================
// 任一步被拒绝、复位或超时均返回 0，不把发送成功误认为合同已经成立。
static uint8_t negotiateVoltage(uint32_t target_mV)
{
    // 上一档的WAIT/Reject不属于本次尝试；未匹配PDO时也不能沿用旧失败标志。
    pd.requestFailed = 0U;
    LOG("[PD] requesting ");
    LOG_U32(target_mV);
    LOG("mV\r\n");
    if(requestVoltage(target_mV) == 0U)
    {
        if(pd.requestActive == 0U) LOG("[PD] no matching fixed PDO\r\n");
        else
        {
            LOG("[PD] Request failed: ");
            switch(pd.transmitResult)
            {
                case PD_TX_BUS_BUSY: LOG("bus did not become idle"); break;
                case PD_TX_PHY_TIMEOUT: LOG("PHY transmit timeout"); break;
                case PD_TX_PEER_RESET: LOG("source sent Hard Reset"); break;
                default: LOG("no matching GoodCRC"); break;
            }
            LOG("; attempts=");
            LOG_U32(pd.transmitAttempts);
            LOG(" expectedID=");
            LOG_U32(pd.transmitId);
            LOG(" ackID=");
            LOG_HEX8(pd.acknowledgeId);
            LOG(" lastRX=");
            LOG_HEX16(pd.lastReceiveHeader);
            LOG(" crcErrors=");
            LOG_U32(pd.receiveCRCErrors);
            LOG(" RDO=");
            LOG_HEX32(readWord(&pdBuffers.transmit[2]));
            LOG(" control=");
            LOG_HEX8(USBPD1->CONTROL);
            LOG(" status=");
            LOG_HEX8(USBPD1->STATUS);
            LOG_NL();
        }
        pd.requestActive = 0U;
        return 0U;
    }
    // Request 已复制到静态发送区，记录原始 RDO 和电流，便于与抓包结果对照。
    const uint32_t request = readWord(&pdBuffers.transmit[2]);
    LOG("[PD] Request RDO=");
    LOG_HEX32(request);
    LOG(" current=");
    LOG_U32((request & 0x3FFU) * 10U);
    LOG("mA, GoodCRC received\r\n");
    uint32_t start = BSP_GetTick1ms();
    while(pd.accepted == 0U)
    {
        pollStartup();
        if(pd.requestFailed != 0U)
        {
            LOG("[PD] Request aborted; last control=");
            LOG_HEX8(pd.lastControl);
            LOG_NL();
            return 0U;
        }
        if((uint32_t)(BSP_GetTick1ms() - start) >= PD_RESPONSE_WAIT_MS)
        {
            LOG("[PD] Accept timeout\r\n");
            pd.requestActive = 0U;
            return 0U;
        }
    }
    LOG("[PD] Accept received; waiting PS_RDY\r\n");
    start = BSP_GetTick1ms();
    while(pd.powerReady == 0U)
    {
        pollStartup();
        if(pd.requestFailed != 0U)
        {
            LOG("[PD] transition aborted; last control=");
            LOG_HEX8(pd.lastControl);
            LOG_NL();
            return 0U;
        }
        if((uint32_t)(BSP_GetTick1ms() - start) >= PD_POWER_WAIT_MS)
        {
            LOG("[PD] PS_RDY timeout\r\n");
            pd.requestActive = 0U;
            return 0U;
        }
    }
    LOG("[PD] PS_RDY received\r\n");
    return 1U;
}

// ============================================================================
// 母线电压确认，负责按宏等待实测电压连续稳定在目标窗口内。
// ============================================================================
// 等待上限由BSP_PD_VOLTAGE_WAIT_MS决定；不修改电压、不启动栅极输出。
static uint8_t waitVoltage(uint32_t target_mV)
{
    const uint32_t start = BSP_GetTick1ms();
    uint32_t stableSince = start;
    // 首次立即报告，随后每 250 ms 报告一次，避免每轮 ADC 采样都生成日志。
    uint32_t lastReport = start - 250U;
    uint32_t voltage = 0U;
    while((uint32_t)(BSP_GetTick1ms() - start) < BSP_PD_VOLTAGE_WAIT_MS)
    {
        pollStartup();
        if(target_mV != BSP_PD_DEFAULT_VOLTAGE * 1000U && pd.powerReady == 0U)
        {
            LOG("[PD] voltage check aborted by protocol reset\r\n");
            return 0U;
        }
        voltage = BSP_GetSourceVoltage_mV();
        const uint32_t now = BSP_GetTick1ms();
        if((uint32_t)(now - lastReport) >= 250U)
        {
            LOG("[PD] VBUS=");
            LOG_U32(voltage);
            LOG("mV target=");
            LOG_U32(target_mV);
            LOG("mV\r\n");
            lastReport = now;
        }
        if(voltage < target_mV * (100U - BSP_PD_VOLTAGE_TOLERANCE_PERCENT) / 100U ||
           voltage > target_mV * (100U + BSP_PD_VOLTAGE_TOLERANCE_PERCENT) / 100U)
            stableSince = now;
        else if((uint32_t)(now - stableSince) >= BSP_PD_VOLTAGE_STABLE_MS)
        {
            LOG("[PD] VBUS stable at ");
            LOG_U32(voltage);
            LOG("mV\r\n");
            return 1U;
        }
    }
    LOG("[PD] voltage settle timeout; VBUS=");
    LOG_U32(voltage);
    LOG("mV\r\n");
    return 0U;
}

// ============================================================================
// 本板 PD 硬件准备，负责接管 CC3/CC4 并确定插接方向。
// ============================================================================
// 关闭调试复用、使能 PD 所需 ISINK 和时钟，再按 0.22 V 比较器检测有效 CC。
static uint8_t hardwareInit(void)
{
    NVIC_DisableIRQ(USBPD1_IRQn);
    RCC->PB2PCENR |= RCC_IOPAEN | RCC_AFIOEN;
    RCC->PB1PCENR |= RCC_PWREN;
    RCC->HBPCENR |= RCC_USBPD1EN;
    (void)RCC->HBPCENR;
    AFIO->PCFR1 = (AFIO->PCFR1 & ~AFIO_PCFR1_SWJ_CFG) | AFIO_PCFR1_SWJ_CFG_DISABLE;
    GPIOA->CFGLR = (GPIOA->CFGLR & ~(GPIO_CFGLR_MODE2 | GPIO_CFGLR_CNF2 |
                        GPIO_CFGLR_MODE3 | GPIO_CFGLR_CNF3)) |
                        GPIO_CFGLR_CNF2_0 | GPIO_CFGLR_CNF3_0;
    PWR->CTLR |= PD_ISINK_ENABLE;
    USBPD1->CONFIG = PD_DMA_EN | IE_RX_ACT | IE_RX_RESET;
    // G8R 无片内有效 Rd，实际使用本板外接的 CC 下拉电阻。
    USBPD1->PORT_CC1 = CC_PD | CC_CE | CC_CVS_22;
    USBPD1->PORT_CC2 = CC_PD | CC_CE | CC_CVS_22;
    pd.receiveId = PD_INVALID_ID;
    pd.acknowledgeId = PD_INVALID_ID;
    // 连续 20 ms 保持同一插接方向，最长等待 500 ms。
    const uint32_t start = BSP_GetTick1ms();
    uint32_t stableSince = start;
    uint8_t last = 0U;
    while((uint32_t)(BSP_GetTick1ms() - start) < 500U)
    {
        uint8_t selected = 0U;
        if((USBPD1->PORT_CC1 & CC_CMPO) != 0U) selected = 1U;
        else if((USBPD1->PORT_CC2 & CC_CMPO) != 0U) selected = 2U;
        const uint32_t now = BSP_GetTick1ms();
        if(selected == 0U || selected != last) stableSince = now;
        last = selected;
        if(selected != 0U && (uint32_t)(now - stableSince) >= 20U)
        {
            if(selected == 2U) USBPD1->CONFIG |= CC_SEL;
            receiveMode();
            LOG("[PD] USBPD1 CC");
            LOG_U32(selected + 2U);
            LOG(" active\r\n");
            return 1U;
        }
    }
    USBPD1->CONTROL = 0U;
    USBPD1->CONFIG = 0U;
    LOG("[PD] no CC attachment; checking 5V input\r\n");
    return 0U;
}

// ============================================================================
// 上电能力日志，负责输出已接收的 PDO 原始值及固定档位的电压电流。
// ============================================================================
// 仅由阻塞初始化调用；每行结束后推进收包及日志发送，不在 PD 中断中格式化日志。
static void logSourceCapabilities(void)
{
    LOG("[PD] Source_Capabilities: ");
    LOG_U32(pd.sourceCount);
    LOG(" PDO(s)\r\n");
    for(uint8_t index = 0U; index < pd.sourceCount; ++index)
    {
        const uint32_t pdo = pd.sourcePDO[index];
        LOG("[PD] PDO ");
        LOG_U32(index + 1U);
        LOG(" raw=");
        LOG_HEX32(pdo);
        if((pdo >> 30) == 0U)
        {
            LOG(" fixed ");
            LOG_U32(((pdo >> 10) & 0x3FFU) * 50U);
            LOG("mV ");
            LOG_U32((pdo & 0x3FFU) * 10U);
            LOG("mA\r\n");
        }
        else LOG(" non-fixed, skipped\r\n");
        pollStartup();
    }
}

// ============================================================================
// 电源能力等待，负责在有界时间内接收能力，必要时主动查询一次。
// ============================================================================
// 上电发现及降档期间收到协议复位后共用；不无界等待，也不修改档位优先级。
static void waitSourceCapabilities(void)
{
    const uint32_t start = BSP_GetTick1ms();
    uint8_t queried = 0U;
    while(pd.sourceCount == 0U && (uint32_t)(BSP_GetTick1ms() - start) < PD_SOURCE_WAIT_MS)
    {
        pollStartup();
        if(queried == 0U && (uint32_t)(BSP_GetTick1ms() - start) >= 500U)
        {
            queried = 1U;
            LOG("[PD] sending Get_Source_Cap\r\n");
            (void)sendMessage(DEF_TYPE_GET_SRC_CAP, 0, 0U);
        }
    }
    if(pd.sourceCount == 0U) LOG("[PD] Source_Capabilities timeout\r\n");
}

// ============================================================================
// 上电 PD 阻塞入口，负责按20、9、5 V优先级请求并有界确认电压。
// ============================================================================
// 1. 配置CC和PD PHY，收集完整能力；协议复位导致能力失效时允许重新等待。
// 2. 从高到低尝试固定档位，缺档、拒绝、超时或电压未稳定均继续下一档。
// 3. 锁定最终目标并返回；全部失败时选择5 V保护目标，startupReady保持0，不停住主循环。
void BSP_PD_Init_Block(void)
{
    // 1. 配置CC和PD PHY，在有界时间内收集能力。
    pd.startupReady = 0U;
    LOG("[PD] discovering source capabilities\r\n");
    const uint8_t connected = hardwareInit();
    if(connected != 0U) waitSourceCapabilities();
    if(pd.sourceCount != 0U) logSourceCapabilities();

    // 2. 优先级与对外公布的固定能力共用同一数组，逆序尝试20 → 9 → 5 V。
    uint32_t selected_mV = BSP_PD_DEFAULT_VOLTAGE * 1000U;
    uint8_t ready = 0U;
    for(uint8_t remaining = PD_FIXED_VOLTAGE_COUNT; remaining != 0U; --remaining)
    {
        const uint32_t target_mV = sinkVoltages_mV[remaining - 1U];
        pollStartup();
        if(remaining != PD_FIXED_VOLTAGE_COUNT)
        {
            LOG("[PD] falling back to ");
            LOG_U32(target_mV);
            LOG("mV\r\n");
        }
        // 仅收到本次WAIT后才等待tSinkRequest；缺少某档PDO时立即尝试下一档。
        if(pd.requestFailed != 0U && pd.lastControl == DEF_TYPE_WAIT)
        {
            const uint32_t waitStart = BSP_GetTick1ms();
            while((uint32_t)(BSP_GetTick1ms() - waitStart) < PD_SINK_REQUEST_WAIT_MS) pollStartup();
        }
        // Hard/Soft Reset会清除能力表；重新接收后仍只尝试本轮剩余的较低档。
        if(connected != 0U && pd.sourceCount == 0U && pd.requestFailed != 0U)
            waitSourceCapabilities();
        const uint8_t negotiated = (pd.sourceCount != 0U) ? negotiateVoltage(target_mV) : 0U;
        // 普通5 V电源没有PD合同，或5 V请求失败但母线已回到默认电压，仍可通过实测确认。
        if((negotiated != 0U || target_mV == BSP_PD_DEFAULT_VOLTAGE * 1000U) &&
           waitVoltage(target_mV) != 0U)
        {
            selected_mV = target_mV;
            ready = 1U;
            break;
        }
    }

    // 3. 全部失败也返回；栅极使能必须检查startupReady，不能把尚未回落的高压误当成5 V。
    if(ready == 0U)
        LOG("[PD] 5V not confirmed; startup continues with gate disabled\r\n");
    pd.requestActive = 0U;
    pd.startupReady = ready;
    pd.lockedVoltage_mV = selected_mV;
    pd.requestPending = 0U;
    LOG("[PD] locked voltage=");
    LOG_U32(selected_mV);
    LOG("mV ready=");
    LOG_U32(ready);
    LOG(", startup continues\r\n");
    if(connected != 0U)
    {
        // SysTick 保持更高优先级，后台只维持同一电压的协议，不提供动态调压接口。
        NVIC_SetPriority(USBPD1_IRQn, 0xC0U);
        NVIC_ClearPendingIRQ(USBPD1_IRQn);
        // 阻塞发送期间可能已经收包并清除了硬件标志，软件队列也必须触发后台消费。
        if(pd.messageCount != 0U || pd.resetReceived != 0U ||
           (USBPD1->STATUS & (IF_RX_ACT | IF_RX_RESET)) != 0U)
            NVIC_SetPendingIRQ(USBPD1_IRQn);
        NVIC_EnableIRQ(USBPD1_IRQn);
    }
}

// ============================================================================
// PD 目标电压读取，负责向板级保护初始化提供本次实际选定的固定档位。
// ============================================================================
uint32_t BSP_GetPDTargetVoltage_mV(void)
{
    return pd.lockedVoltage_mV;
}

// ============================================================================
// PD上电确认状态读取，仅返回启动时的实测结果，不把后台收包当成供电正常。
// ============================================================================
uint8_t BSP_GetPDStartupReady(void)
{
    return pd.startupReady;
}

// ============================================================================
// PD 后台中断，负责及时确认报文及回复必要控制消息，保持已选定的固定电压。
// ============================================================================
// 不调用日志或电压 ADC；新能力和软复位后的能力仅允许重申锁定电压，不改选其他档位。
void USBPD1_IRQHandler(void)
{
    NVIC_DisableIRQ(USBPD1_IRQn);
    pollReceive();
    processMessages();
    if(pd.requestPending != 0U)
    {
        pd.requestPending = 0U;
        (void)requestVoltage(pd.lockedVoltage_mV);
    }
    // 分次处理发送期间入队的消息，保留每次中断的有界工作量。
    if(pd.messageCount != 0U || pd.resetReceived != 0U || pd.requestPending != 0U)
        NVIC_SetPendingIRQ(USBPD1_IRQn);
    NVIC_EnableIRQ(USBPD1_IRQn);
}
