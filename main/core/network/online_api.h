/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * online_api.h -- 在线音乐接口（api-enhanced，网易云原生接口风格）
 *
 *   - 服务：`api-enhanced`，使用网易云原始 JSON；
 *   - 主机：`ONLINE_API_HOST`，端口 443，HTTPS；
 *   - 音质：`/song/url/v1?...&level=exhigh`（exhigh = 320k，不登录也给）；
 *   - **必须带 `realIP`**（一个国内 IPv4）：服务端跑在境外机房，不带这个参数时网易云
 *     按请求来源 IP 判区域版权，几乎每首都是"亲爱的,暂无版权"（实测 36 首只放出 5 首）；
 *     带上后同一批 16/16 都能拿到直链（VIP 曲目自动降到 128k）。见 `ONLINE_API_REAL_IP`；
 *   - HTTPS 校验证书及主机名；媒体下载与账号接口使用独立连接。
 *
 * 在线播放由 online_stream 负责环形缓冲和写卡；封面和非流式格式使用文件下载接口。
 */

#pragma once

#define ONLINE_API_HOST "music.api.yezau.com"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 一次搜索最多取多少首（内存与接口默认分页都按这个来） */
#define ONLINE_MAX_RESULTS 24
/** 歌名 / 歌手 / 专辑字段的缓冲长度（按 UTF-8 字节算） */
#define ONLINE_NAME_LEN   128
#define ONLINE_ARTIST_LEN 96
#define ONLINE_ALBUM_LEN  96

/** 一条搜索结果 */
typedef struct {
    int64_t id;                        /**< 网易云歌曲 id */
    char name[ONLINE_NAME_LEN];        /**< 歌名 */
    char artist[ONLINE_ARTIST_LEN];    /**< 歌手（多个用 / 连接） */
    char album[ONLINE_ALBUM_LEN];      /**< 专辑名 */
    int duration_ms;                   /**< 时长 */
} online_track_t;

/**
 * @brief 按关键词搜歌
 *
 * 走 `GET /search?keywords=<kw>&limit=<max>&type=1`，解析 `result.songs[]`。
 *
 * @param keywords UTF-8 关键词（中文可用，内部会 URL 编码）
 * @param out      输出数组
 * @param max      数组容量（不超过 ONLINE_MAX_RESULTS）
 * @param count    实际条数
 * @return ESP_OK 表示请求与解析都成功（可能 count == 0）
 */
esp_err_t online_api_search(const char *keywords, online_track_t *out, int max, int *count);

/**
 * @brief 用歌曲 id 换可下载的直链
 *
 * 依次尝试 `level=exhigh → higher → standard`（未登录设备高音质多半给 null，
 * 128k 常常还能拿到）。三档都拿不到返回 ESP_ERR_NOT_FOUND。
 */
esp_err_t online_api_get_url(int64_t id, char *url, size_t url_len);

/**
 * @brief 查这首有没有版权（拿不到音源就提前知道，省掉三次白跑的直链请求）
 *
 * 走 `GET /check/music?id=<id>`，应答形如 `{"success":false,"message":"亲爱的,暂无版权"}`。
 * 网络失败时返回错误，调用方应当按"可能可播"处理。
 */
esp_err_t online_api_check_music(int64_t id, bool *available);

/**
 * @brief 取歌词（LRC 文本）
 *
 * 走 `GET /lyric?id=<id>`，解析 `lrc.lyric`。纯音乐/无歌词返回 ESP_ERR_NOT_FOUND。
 */
esp_err_t online_api_get_lyric(int64_t id, char *lyric, size_t lyric_len);

/**
 * @brief 取封面图地址（JPEG）
 *
 * 走 `GET /song/detail?ids=<id>`，解析 `songs[0].al.picUrl`，并追加
 * `?param=460y460.jpeg` 让服务端直接给 460×460 的 JPEG（LVGL 侧只认 JPEG）。
 */
esp_err_t online_api_get_pic_url(int64_t id, char *url, size_t url_len);

/**
 * @brief 把直链下载到文件（边收边写，不整首放内存）
 *
 * @param url       直链（http/https 均可，服务端给的多半是 http 的 CDN 直链）
 * @param path      目标路径（已含挂载点，例如 "/sdcard/music/online/123.mp3"）
 * @param bytes_out 实际写入字节数，可为 NULL
 * @return ESP_OK 成功
 */
esp_err_t online_api_download(const char *url, const char *path, size_t *bytes_out);

#ifdef __cplusplus
}
#endif
