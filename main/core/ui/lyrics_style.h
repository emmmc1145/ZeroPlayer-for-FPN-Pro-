/**
 * @file lyrics_style.h
 * @brief 歌词页背景样式（黑色遮罩 / 高斯模糊 / 无），持久化在 NVS
 *
 * 三种样式的区别只在"歌词页背景图怎么来"，不影响歌词本身：
 *   - 黑色遮罩：封面压暗 50% 烘焙成位图（`lyrics_ui.c` 的 `build_bg_bitmap()`）
 *   - 高斯模糊：CPU1 上跑的盒式模糊（`lyrics_bg.c`），比压暗更"退后"、辨识度更低
 *   - 无      ：直接用封面原图，不做任何处理（最亮，字容易看不清，给喜欢原图的人）
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LYRICS_STYLE_BLUR = 0,  /* 高斯模糊（默认） */
    LYRICS_STYLE_SCRIM = 1, /* 黑色遮罩：封面压暗 50% */
    LYRICS_STYLE_NONE = 2,  /* 无：封面原样 */
} lyrics_style_t;

/** @brief 从 NVS 读一次样式；没存过则用默认（高斯模糊）。可在任意线程调用。 */
void lyrics_style_init(void);

/** @brief 当前样式。 */
lyrics_style_t lyrics_style_get(void);

/**
 * @brief 改样式并存盘。
 *
 * 只落盘，不碰 LVGL：歌词页在自己的 100ms 定时器里发现样式变了会自己换背景图，
 * 所以这一句可以在 LVGL 回调里调，也可以不在 LVGL 线程调。
 */
void lyrics_style_set(lyrics_style_t style);

/** @brief 中文名（给设置页显示）："高斯模糊" / "黑色遮罩" / "无"。 */
const char *lyrics_style_name(lyrics_style_t style);

#ifdef __cplusplus
}
#endif
