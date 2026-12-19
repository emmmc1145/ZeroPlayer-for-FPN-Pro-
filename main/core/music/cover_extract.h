/**
 * @file cover_extract.h
 * @brief 从音频文件里把内嵌封面（JPEG）原样抠出来存成独立文件
 *
 * 用途：设置 → 扫描音乐 → "扫描时转码封面"打开后，扫描时给每首歌导出一张
 * `<封面缓存目录>/<文件名>.jpg`，以后列表/播放页取封面就不必再解一遍标签。
 *
 * 只做"提取"，不做像素级转码：内嵌封面本来就是 JPEG，原样落盘即可，
 * 这样既快又不会二次损失画质（真正的缩放由播放页的 esp_new_jpeg 负责）。
 *
 * 支持：MP3/AAC（ID3v2.2 PIC / ID3v2.3-2.4 APIC）、FLAC（PICTURE 块）。
 * M4A/OGG/WAV 的内嵌图暂不处理，返回 ESP_ERR_NOT_SUPPORTED。
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"

/**
 * @brief 预渲染：把内嵌封面解成 460x460 RGB565 原始像素写到 out_path（423,200 字节）
 *
 * 播放页读这个文件就是 fread + memcpy，不需要再解码/缩放，换歌时封面出图快得多。
 * @return ESP_OK / ESP_ERR_NOT_FOUND（没有内嵌封面）/ ESP_ERR_NOT_SUPPORTED（容器不支持）
 */
esp_err_t cover_render_raw(const char *audio_path, const char *out_path);

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 提取内嵌封面并写到 out_path
 *
 * @param audio_path 音频文件路径（/sdcard/music/...）
 * @param out_path   输出 JPEG 路径（目录需已存在）
 * @return ESP_OK 写出成功；ESP_ERR_NOT_FOUND 没有内嵌封面；
 *         ESP_ERR_NOT_SUPPORTED 该容器暂不支持；其它为 IO 错误
 */
esp_err_t cover_extract_to_file(const char *audio_path, const char *out_path);

#ifdef __cplusplus
}
#endif
