/**
 * @file player_ui.h
 * @brief 播放器主界面（照设计稿还原：进度条 + 上一首/播放/下一首 + 循环/音量）
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 界面上的三个可点操作，由上层（music_player）注册回调处理 */
typedef enum {
    PLAYER_UI_ACT_PLAY_PAUSE = 0, /**< 点了中间的大按钮 */
    PLAYER_UI_ACT_PREV,           /**< 点了上一首 */
    PLAYER_UI_ACT_NEXT,           /**< 点了下一首 */
    PLAYER_UI_ACT_ORDER,          /**< 点了左下角的播放顺序图标 */
} player_ui_action_t;

/** 操作回调：在 LVGL 任务上下文里被调用，可以安全地直接动 UI */
typedef void (*player_ui_action_cb_t)(player_ui_action_t act);

/** 创建并切到播放器界面（会自动清掉旧界面的元素） */
void player_ui_show(void);
void player_ui_apply_theme(void);
void player_ui_apply_layout(void);

/** 注册操作回调（可为 NULL，此时按钮只切换图标、不产生实际动作） */
void player_ui_dispatch_action(player_ui_action_t action);
void player_ui_refresh_quick_panel(void);
void player_ui_set_action_cb(player_ui_action_cb_t cb);

/** 更新进度条，percent 取 0..100 */
void player_ui_set_progress(uint8_t percent);

/** 更新时间文字，如 "1:23" / "4:05"；传 NULL 表示保持原样 */
void player_ui_set_time(const char *current, const char *total);

/** 设置播放按钮的图标状态（true = 正在播放，显示暂停符号） */
void player_ui_set_playing(bool playing);

/**
 * 设置左下角播放顺序图标的显示（数值与 music_order_t 对齐）
 *
 * @param order 0 = 顺序（循环箭头，白）、1 = 单曲循环（循环箭头 + 角标"1"，青色）、
 *              2 = 随机（交叉箭头，青色）
 *
 * 只改显示，不产生动作；点图标会通过 PLAYER_UI_ACT_ORDER 回调交给上层。
 */
void player_ui_set_order(int order);

/**
 * 设置背景封面（传 lv_image_dsc_t*；NULL = 撤掉封面，回到纯深色底）
 *
 * 只能在持有 LVGL 锁时调用。封面上会盖一层 50% 黑色蒙版，
 * 保证白图标/文字在亮色封面上依然清晰。
 */
void player_ui_set_cover(const void *src);

/**
 * 在屏幕顶部弹一条提示（例如"解码失败，5s 后播放下一首"）
 *
 * @param text         提示文字；中文需要 SD 卡上的 TTF 字体，无 TTF 时只能显示 ASCII
 * @param auto_hide_ms 多少毫秒后自动收起，0 = 一直留着（由调用方再关）
 *
 * 要求已持有 LVGL 锁。提示条本身不拦截触摸，弹出期间按钮照样能点。
 */
void player_ui_show_toast(const char *text, uint32_t auto_hide_ms);

/**
 * 设置顶部曲目信息：白色歌名 + 演唱者 + 文件信息（三行）
 *
 * @param title  歌名（可含中文，用 TTF/位图字体）；NULL 或空串则清空
 * @param artist 演唱者（浅灰）；NULL 或空串则空着
 * @param info   文件信息（更暗一档，如 "MP3 | 48.0 kHz | 16 bit"）；NULL 或空串则清空
 *
 * 要求已持有 LVGL 锁。三行都挂在控制层里，收起控制界面时会一起淡出。
 */
void player_ui_set_track_info(const char *title, const char *artist, const char *info);

/** 收起顶部提示条（要求已持有 LVGL 锁） */
void player_ui_hide_toast(void);

/**
 * @brief 从别的页面（歌词页/歌曲列表）切回播放页
 *
 * 播放页的屏幕对象一直存在，只是被别的屏幕顶上去了，这里重新 lv_screen_load 即可。
 * 要求已持有 LVGL 锁。
 */
void player_ui_resume(void);

/** 销毁界面 */
void player_ui_destroy(void);

#ifdef __cplusplus
}
#endif
