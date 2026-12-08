//
// Created by dxxdx on 2026/12/8.
//

#ifndef CH32M_40KHZDRIVER_POWERLIST_H
#define CH32M_40KHZDRIVER_POWERLIST_H

#include "PowerFrame.h"

// manager 持有的初扫曲线，记录按频率递增排列，完成后保留供调试读取。
typedef struct
{
    // 静态平坦记录区，仅 Service 按顺序填写有效前缀。
    PowerPoint points[POWER_SCAN_POINT_COUNT];
    // 已完成的频点数，也是下一个待填写位置。
    uint16_t count;
    // 已完成前缀中的最大电流位置；相等时保留较低频率的先到记录。
    uint16_t bestIndex;
} PowerList;

// ============================================================================
// 初扫初始化，负责重置有效前缀及峰值索引，不改写硬件。
// ============================================================================
void PowerList_Init(PowerList *self);

// ============================================================================
// 初扫帧提交，负责保存一个已完成频点并更新最大电流索引。
// ============================================================================
// 调用方必须依次提交 FIRST_STEP+count 对应的有效帧，且 count 尚未达到容量。
// 返回 1 表示全部频点完成，0 表示还需继续；不使用 0 作为电流比较初值。
uint8_t PowerList_Service(PowerList *self, const PowerPoint *point);

#endif //CH32M_40KHZDRIVER_POWERLIST_H
