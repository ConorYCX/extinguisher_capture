#pragma once
#include "esp_timer.h"
// 从启动起计时。正常业务在 6 分钟内尽量有序退出，留一分钟用于清理。
static inline unsigned wake_remaining_ms(unsigned maximum)
{
    int64_t left = (360000000LL - esp_timer_get_time()) / 1000;
    return left <= 0 ? 0 : left < maximum ? (unsigned)left : maximum;
}
