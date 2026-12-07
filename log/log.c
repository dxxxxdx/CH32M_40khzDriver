#include "log.h"
#include <string.h>

static const char hexDigits[] = "0123456789ABCDEF";

// ============================================================================
// 十进制转换入队，负责转换无符号幅值、按需添加负号并复制到日志缓冲。
// ============================================================================
// 12 字节临时数组可容纳 32 位幅值、负号及结尾零字节。
static uint16_t writeDecimal(Log *self, uint32_t magnitude, uint8_t negative)
{
    char text[12];
    uint8_t position = sizeof(text) - 1U;
    text[position] = '\0';
    do
    {
        text[--position] = '0' + magnitude % 10U;
        magnitude /= 10U;
    } while(magnitude != 0U);
    if(negative != 0U) text[--position] = '-';
    return LogWrite(self, &text[position]);
}

// ============================================================================
// 预留区单字节写入，负责写入一个字符并返回环形缓冲中的下一个位置。
// ============================================================================
// 调用方必须已经确认整条记录的剩余空间，写完后统一发布位置及占用字节数。
static uint16_t putBufferedByte(Log *self, uint16_t position, uint8_t byte)
{
    (*self->buffer)[position] = byte;
    return (position + 1U) % LOG_BUFFER_BYTES;
}

// ============================================================================
// 日志入队，负责将整条字符串写入环形缓冲区。
// ============================================================================
// 1. 按剩余空间检查整条字符串是否可写入。
// 2. 跨缓冲区末尾时分两段复制，更新写入位置及待发送字节数。
uint16_t LogWrite(Log *self, const char *text)
{
    // 1. 按剩余空间检查整条字符串是否可写入。
    // 在途数据仍计入 usedBytes，写入端不能覆盖 DMA 借用的区间。
    const uint16_t freeBytes = LOG_BUFFER_BYTES - self->usedBytes;
    uint16_t length = 0U;
    while(text[length] != '\0')
    {
        if(length == freeBytes) return 0U;
        ++length;
    }
    if(length == 0U) return 0U;

    // 2. 跨缓冲区末尾时分两段复制，更新写入位置及待发送字节数。
    // firstLength 来自写入位置至缓冲区末尾的可用连续长度。
    uint16_t firstLength = LOG_BUFFER_BYTES - self->writeOffset;
    if(firstLength > length) firstLength = length;
    memcpy(&(*self->buffer)[self->writeOffset], text, firstLength);
    if(firstLength < length)
    {
        memcpy(*self->buffer, &text[firstLength], length - firstLength);
    }
    self->writeOffset = (self->writeOffset + length) % LOG_BUFFER_BYTES;
    self->usedBytes += length;
    return length;
}

// ============================================================================
// 无符号十进制日志入队，负责转换并提交一个 uint32_t。
// ============================================================================
uint16_t LogWriteU32(Log *self, uint32_t value)
{
    return writeDecimal(self, value, 0U);
}

// ============================================================================
// 有符号十进制日志入队，负责转换并提交一个 int32_t。
// ============================================================================
// 负值在无符号域取幅值，保证 INT32_MIN 不发生有符号取负溢出。
uint16_t LogWriteI32(Log *self, int32_t value)
{
    const uint8_t negative = value < 0;
    const uint32_t magnitude = negative != 0U ? 0U - (uint32_t)value : (uint32_t)value;
    return writeDecimal(self, magnitude, negative);
}

// ============================================================================
// 定宽十六进制日志入队，负责添加 0x 前缀、补零并提交低位 HEX 文本。
// ============================================================================
uint16_t LogWriteHex(Log *self, uint32_t value, uint8_t digits)
{
    char text[11];
    text[0] = '0';
    text[1] = 'x';
    for(uint8_t index = 0U; index < digits; ++index)
    {
        // 从指定宽度的最高半字节开始输出，屏蔽宽度之外的高位。
        text[2U + index] = hexDigits[(value >> (4U * (digits - 1U - index))) & 0xFU];
    }
    text[2U + digits] = '\0';
    return LogWrite(self, text);
}

// ============================================================================
// 字节数组 HEX 入队，负责预留整段空间并直接展开到环形缓冲。
// ============================================================================
// 1. 按剩余空间检查 3 × length - 1 个输出字符是否能完整放下。
// 2. 逐字节写入两位 HEX 及字节间空格，最后统一发布写入位置。
uint16_t LogWriteHexBytes(Log *self, const uint8_t *data, uint32_t length)
{
    // 1. 按剩余空间检查 3 × length - 1 个输出字符是否能完整放下。
    if(length == 0U) return 0U;
    const uint16_t freeBytes = LOG_BUFFER_BYTES - self->usedBytes;
    // 先比较长度上限，再乘三，避免超长输入使展开长度发生整数溢出。
    if(length > (freeBytes + 1U) / 3U) return 0U;
    const uint16_t outputBytes = length * 3U - 1U;

    // 2. 逐字节写入两位 HEX 及字节间空格，最后统一发布写入位置。
    uint16_t position = self->writeOffset;
    for(uint32_t index = 0U; index < length; ++index)
    {
        if(index != 0U) position = putBufferedByte(self, position, ' ');
        position = putBufferedByte(self, position, hexDigits[data[index] >> 4]);
        position = putBufferedByte(self, position, hexDigits[data[index] & 0xFU]);
    }
    self->writeOffset = position;
    self->usedBytes += outputBytes;
    return outputBytes;
}

// ============================================================================
// 日志周期服务，负责在主循环中推进 DMA 发送及缓冲区归还。
// ============================================================================
// 1. 检查在途发送；忙时返回，出错时保留数据，成功后释放已发送区间。
// 2. 有待发送数据时提交一个连续区间，不在此处等待发送完成。
void LogService(Log *self)
{
    // 1. 检查在途发送；忙时返回，出错时保留数据，成功后释放已发送区间。
    if(self->transmitLength != 0U)
    {
        const uint8_t state = self->pollTransmit();
        if(state == LOG_TRANSMIT_BUSY) return;
        if(state == LOG_TRANSMIT_ERROR)
        {
            self->transmitLength = 0U;
            return;
        }
        self->readOffset = (self->readOffset + self->transmitLength) % LOG_BUFFER_BYTES;
        self->usedBytes -= self->transmitLength;
        self->transmitLength = 0U;
    }

    // 2. 有待发送数据时提交一个连续区间，不在此处等待发送完成。
    if(self->usedBytes == 0U) return;
    // 本次仅借用读取位置至缓冲区末尾的连续数据，回绕后的数据留待下一次发送。
    uint16_t length = LOG_BUFFER_BYTES - self->readOffset;
    if(length > self->usedBytes) length = self->usedBytes;
    if(self->transmit(&(*self->buffer)[self->readOffset], length) != 0U)
    {
        self->transmitLength = length;
    }
}
