/**
 * @file lyrics_bg.h
 * @brief 歌词页背景：把当前封面做一次高斯模糊（低分辨率 + 多次盒式），异步出图
 *
 * 用法（全在 LVGL 线程里）：
 *   s_bg_img 建好后先贴原封面，然后每个 tick 调一次
 *   lyrics_bg_get()；返回非 NULL 就 lv_image_set_src() 换成模糊图 —— 换一次就够，
 *   之后每帧只是 1:1 拷贝一张不透明位图，滚动歌词不会因为模糊而卡。
 *
 * 模糊本身跑在 CPU1 的低优先级任务里（不占 LVGL 的核），一页最多做一次。
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 取"当前封面对应的模糊背景"，没准备好返回 NULL。
 *
 * 首次调用会顺手把转码任务踢起来；同一代封面只会请求一次。
 */
const lv_image_dsc_t *lyrics_bg_get(void);

/** @brief 丢弃状态（换歌/退出歌词页后调用），下次 get 会按新封面重新转码。 */
void lyrics_bg_reset(void);

#ifdef __cplusplus
}
#endif
