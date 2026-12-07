#ifndef LOG_CH32_H
#define LOG_CH32_H

#include "log.h"

// 本板唯一日志实例，上电时静态初始化；通过 UART DMA 发送缓冲内容。
extern Log g_Log;

// 仅将字符串复制到缓冲区，返回入队字节数；空间不足时整条丢弃并返回 0。
// 参数仅求值一次，写入后仅由 LogService(&g_Log) 启动发送。
#define LOG(text) LogWrite(&g_Log, (text))

// 以下宏均仅写日志缓冲，不查询外设、不等待串口；参数各求值一次。
// 十进制整数，不添加空格或换行。
#define LOG_U32(value) LogWriteU32(&g_Log, (uint32_t)(value))
#define LOG_I32(value) LogWriteI32(&g_Log, (int32_t)(value))
// 带 0x 前缀的定宽大写 HEX，默认输出 32 位，窄宽度仅保留低位。
#define LOG_HEX8(value) LogWriteHex(&g_Log, (uint8_t)(value), 2U)
#define LOG_HEX16(value) LogWriteHex(&g_Log, (uint16_t)(value), 4U)
#define LOG_HEX32(value) LogWriteHex(&g_Log, (uint32_t)(value), 8U)
#define LOG_HEX(value) LOG_HEX32(value)
// 字节数组按内存顺序展开为 AA BB CC；输出过长时整段丢弃。
#define LOG_BYTES(data, length) LogWriteHexBytes(&g_Log, (const uint8_t *)(data), (uint32_t)(length))
#define LOG_NL() LogWrite(&g_Log, "\r\n")

#endif // LOG_CH32_H
