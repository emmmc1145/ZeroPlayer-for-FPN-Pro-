/**
 * @file glyph_prewarm.h
 * @brief 后台字形预热：把曲目/目录名的 TTF 字形提前栅格化进缓存
 *
 * 为什么需要：FreeType 的位图要到绘制那一帧才真正渲染（每个汉字 8~10ms）。
 * 列表改成虚拟滚动后每屏只有 9 行，但用户一滑就会带进新的一行 ——
 * 若那行文字没热过，滚动会在那一帧卡住一两百毫秒。
 *
 * 做法：进播放器后起一个 20ms 的 LVGL 定时器，每拍只热 3 个字形（约 25ms，
 * 低于一帧阈值），把所有曲名/目录名慢慢热一遍；热完之后滚动就是纯命中缓存。
 *
 * 所有函数必须在持 LVGL 锁的上下文调用。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 开始预热（幂等：已在跑就直接返回；曲库变了要先 cancel 再 start） */
void glyph_prewarm_start(void);

/** 取消预热并清掉快照 */
void glyph_prewarm_cancel(void);

/** 是否还在预热 */
bool glyph_prewarm_busy(void);

#ifdef __cplusplus
}
#endif
