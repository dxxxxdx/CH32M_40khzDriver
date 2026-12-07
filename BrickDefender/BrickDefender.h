//
// Created by dxxdx on 2026/11/30.
//

#ifndef CH32M_40KHZDRIVER_BRICKDEFENDER_H
#define CH32M_40KHZDRIVER_BRICKDEFENDER_H

#include <stdint.h>
#ifndef BRICKDEFENDER_DELAY_MS
#define BRICKDEFENDER_DELAY_MS 300u
#endif

// 每 1 ms 采样一次，保持 100 ms 上电按键检测窗口。
#define BRICKDEFENDER_KEY_SAMPLES 100u






void BrickDefender(void);











#endif //CH32M_40KHZDRIVER_BRICKDEFENDER_H
