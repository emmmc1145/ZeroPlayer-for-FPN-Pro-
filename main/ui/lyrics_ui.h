/**
 * @file lyrics_ui.h
 * @brief 歌词页（右滑进入）：模糊封面 + 居中滚动歌词 + 底部进度
 *
 * 视觉参考手机音乐 App 的"歌词"页：整屏是封面的模糊放大版，压一层暗色，
 * 中间是一列歌词，当前行白色高亮并自动滚到屏幕正中，其余行暗下去。
 *
 * 用法：由 player_ui 的手势回调调 lyrics_ui_show()（需要已持 LVGL 锁），
 * 页面自己起一个定时器跟着播放位置滚歌词；lyrics_ui_hide() 销毁整页。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 歌词页的歌词字号（px）。界面其他地方用 24，这里按需求用 26。 */
#define LYRICS_UI_FONT_SIZE 26

/**
 * @brief 打开歌词页（已持 LVGL 锁时调用）
 * @param cover_src 当前封面 lv_image_dsc_t*，NULL 表示没有封面（用纯色兜底）
 */
void lyrics_ui_show(const void *cover_src);

/** 关闭并销毁歌词页（已持 LVGL 锁时调用；没打开时安全） */
void lyrics_ui_hide(void);
void lyrics_ui_bench(void); /* 临时基准，验证完删 */

/** 歌词页当前是否打开 */
bool lyrics_ui_is_visible(void);

/** 当前播放位置（毫秒）变化后由外部推送；不推也有一条 200ms 定时器自己取 */
void lyrics_ui_set_position(int64_t ms);

#ifdef __cplusplus
}
#endif
