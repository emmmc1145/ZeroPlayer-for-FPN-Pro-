/**
 * @file lvgl_port.h
 * @brief LVGL 8.4 移植层：绘制缓冲、flush 回调、tick、专用任务与互斥锁
 *
 * 设计要点（基于 espressif/esp_lvgl_adapter）：
 *   - 适配器创建独立 LVGL 任务跑 lv_timer_handler()，固定 Core0（UI 与刷屏不跨核抢占）
 *   - 显示注册、绘制缓冲分配（PSRAM 双缓冲）、flush/传输完成回调由适配器接管
 *   - 非 LVGL 任务改界面一律先 lvgl_port_lock()
 *   - tick 由适配器的 esp_timer 周期回调喂 lv_tick_inc()，不要再开 LV_TICK_CUSTOM
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_types.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 LVGL 并启动刷新任务
 *
 * @param panel_handle 已初始化好的面板句柄（display_get_panel_handle()）
 * @return ESP_OK 成功
 */
esp_err_t lvgl_port_init(esp_lcd_panel_handle_t panel_handle);

/**
 * @brief 取 LVGL 互斥锁（可重入使用需自行配对 unlock）
 * @param timeout_ms 0 表示永久等待，其它值是最长等待毫秒数
 * @return true 拿到锁
 */
bool lvgl_port_lock(uint32_t timeout_ms);

/** @brief 释放 LVGL 互斥锁 */
void lvgl_port_unlock(void);

/**
 * @brief 把触摸句柄交给 LVGL（建一个 POINTER 类型的输入设备）。
 *
 * 触摸控制器初始化要等约 400ms 复位，所以在它成功之后单独调这个，
 * 而不是塞进 lvgl_port_init（那样开机画面要白等半秒）。
 *
 * @param tp esp_lcd_touch 句柄；传 NULL 表示暂无触摸（read_cb 恒返回松开）
 */
void lvgl_port_set_touch_handle(esp_lcd_touch_handle_t tp);

/** 滑动方向回调：手指抬起时，如果位移够长且方向明确就回调一次
 *
 * 为什么不直接用 LV_EVENT_GESTURE：那个方向是 LVGL 内部按"位移 + 速度"猜的，
 * 实测竖滑会被判成横向；而且事件要靠在对象链上冒泡，目标对象不设 EVENT_BUBBLE
 * 就收不到。这里改成自己按 20ms 采一次坐标来判定，谁都用同一套。
 */
typedef void (*lvgl_port_swipe_cb_t)(lv_dir_t dir);

/** 注册/清除（传 NULL）滑动回调；同一时刻只有一个页面持有 */
lvgl_port_swipe_cb_t lvgl_port_get_swipe_cb(void);
void lvgl_port_set_swipe_cb(lvgl_port_swipe_cb_t cb);

/** 本次按下→抬起是否移动过（>12px）。页面用它丢弃"滑动带出来的 CLICKED" */
bool lvgl_port_touch_moved(void);

/** 清空当前这一手的记账（切屏时调）。
 *
 * 换页面通常发生在"抬起"派发过程中，这一手的起点还留在旧页面的坐标上；
 * 不清掉的话，紧接着的那次上划会拿旧起点算位移，被判成"没动"或方向错，
 * 表现就是"选完歌再上划没反应"。
 */
void lvgl_port_reset_gesture(void);

#ifdef __cplusplus
}
#endif
