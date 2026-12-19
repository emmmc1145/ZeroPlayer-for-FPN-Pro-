/**
 * @file lvgl_tick_custom.h
 * @brief LVGL 8.4 tick 来源（本工程本地新增）
 *
 * sdkconfig 里设了：
 *   CONFIG_LV_TICK_CUSTOM=y
 *   CONFIG_LV_TICK_CUSTOM_INCLUDE="lvgl_tick_custom.h"
 * lv_conf_internal.h 会 include 本文件，而 LV_TICK_CUSTOM_SYS_TIME_EXPR
 * 默认展开成 (millis())，所以这里给一个读 esp_timer 的 millis() 即可。
 *
 * ⚠ 不要用 esp_timer 周期回调去喂 lv_tick_inc()：IDF 6.x 的 esp_timer 有任务/中断
 *   两条派发通道，混用会丢某一路闹钟，表现为整屏定格但日志无异常。
 *   直接读时间没有这个副作用，也不占一个 1ms 定时器。
 */
#ifndef LVGL_TICK_CUSTOM_H
#define LVGL_TICK_CUSTOM_H

#include <stdint.h>

#include "esp_timer.h"

static inline uint32_t millis(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

#endif /* LVGL_TICK_CUSTOM_H */
