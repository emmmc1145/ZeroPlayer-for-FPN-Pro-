/**
 * @file cover_art.h
 * @brief 曲目封面：从解码库的元数据通道取图，解码后贴到播放界面背景上
 *
 * 数据流：
 *   espaudiocore 解码任务 --on_meta(APIC/PICTURE/covr)--> cover_art_on_meta()  只做 memcpy
 *   cover_art 自己的任务 --S31 硬件 JPEG 解码--> 写 460x460 RGB565 画布
 *                                        --每写完一条横带--> 立刻 invalidate 局部区域
 *
 * 取图有三层兜底（照参考项目的做法）：
 *   1. 内嵌封面（JPEG，优先 picture type = 3 的正面图）；
 *   2. 同目录封面文件（cover/folder/front/album/封面 等命名的 .jpg/.jpeg）；
 *   3. 都没有 → 程序生成的深色渐变占位图（保证界面永远不留空背景）。
 * 内嵌封面是 PNG/WebP 或尺寸超硬件解码范围时，同样落到第 2/3 层，而不是干脆不显示。
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "espaudiocore.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 建立封面画布（PSRAM）、唤醒信号量与后台解码任务
 *
 * 必须在 music_player_init() 之前调用（播放时才会挂元数据回调）。
 */
esp_err_t cover_art_init(void);

/**
 * @brief 元数据回调（解码任务上下文）
 *
 * 只做"把图片字节拷进 PSRAM + 通知解码任务"，绝不阻塞、绝不碰 LVGL。
 * 不是 JPEG 封面（比如 ID3 的文本帧、PNG 封面）只记日志，由上层兜底。
 */
void cover_art_on_meta(void *user, const espaudiocore_meta_t *meta);

/**
 * @brief 记录当前曲目路径：内嵌封面不可用时用它去找同目录封面
 *
 * 在 espaudiocore_begin() 之前调用（路径必须是含挂载点的绝对路径）。
 */
void cover_art_set_track(const char *path);

/**
 * @brief 内嵌封面没来/不可用时，走目录封面 → 内置占位图（非阻塞）
 *
 * 上层在起播后等一小段时间调用一次即可；重复调用无副作用。
 */
void cover_art_fallback(void);

/**
 * @brief 当前是否已经有一张封面（含占位图）挂在界面上
 */
bool cover_art_has_cover(void);

/**
 * @brief 换曲/停播时丢弃当前封面（非阻塞）
 *
 * 真正的隐藏由解码任务在 LVGL 锁内完成，避免调用者可能已持有 LVGL 锁时重入死锁。
 */
void cover_art_clear(void);


/**
 * @brief 取"当前正在显示的那张封面"的描述符（460x460 RGB565）
 *
 * 用途：歌词页换歌时模糊图还没算好，先拿原图顶上，等模糊好了再换——
 * 比"等模糊算完再一起换"少一段黑屏/旧图。
 *
 * @return lv_image_dsc_t*；还没有任何封面时返回 NULL
 */
const lv_image_dsc_t *cover_art_get_cover_dsc(void);

/**
 * @brief 封面代数：每换上一张新封面就 +1（模糊图还没跟上时它就变了）
 */
uint32_t cover_art_get_cover_gen(void);


#ifdef __cplusplus
}
#endif
