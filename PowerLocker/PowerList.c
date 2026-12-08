//
// Created by dxxdx on 2026/12/8.
//

#include "PowerList.h"

// ============================================================================
// 初扫初始化，负责使曲线全部记录失效，下一帧重新建立峰值基准。
// ============================================================================
void PowerList_Init(PowerList *self)
{
    self->count = 0U;
    self->bestIndex = 0U;
}

// ============================================================================
// 初扫帧提交，负责保存当前记录，并在电流严格增加时更新峰值位置。
// ============================================================================
uint8_t PowerList_Service(PowerList *self, const PowerPoint *point)
{
    const uint16_t index = self->count;
    self->points[index] = *point;
    if(index == 0U || point->current_mA > self->points[self->bestIndex].current_mA)
        self->bestIndex = index;
    self->count = index + 1U;
    return (self->count == POWER_SCAN_POINT_COUNT) ? 1U : 0U;
}
