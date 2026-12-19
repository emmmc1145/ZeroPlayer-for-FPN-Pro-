#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 显示/更新侧边音量条（手机上那种一按音量键就从侧边浮出来的小面板）。
 *
 * 面板建在 `lv_layer_top()` 上，所以切屏（app_ui / font_demo / player_ui）都不会
 * 把它带走。每次调用都会重新计时，1.6 秒后自动淡出。
 *
 * **必须在持有 LVGL 锁的情况下调用。**
 *
 * @param level 0~100
 */
void volume_ui_show(int level);

/**
 * @brief 注册"音量条开始收起"的回调
 *
 * 收起发生在 LVGL 定时器里（已持锁），回调里可以做 NVS 写这种几毫秒的活。
 * 用来把当前音量落盘：用户调完停手、条子自动消失的那一刻存一次。
 *
 * @param cb 回调（NULL = 取消）
 */
void volume_ui_set_hide_cb(void (*cb)(void));

/** @brief 销毁面板（重新创建前先调，正常情况下不用管）。 */
void volume_ui_destroy(void);

#ifdef __cplusplus
}
#endif
