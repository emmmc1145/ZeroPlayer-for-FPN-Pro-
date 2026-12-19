/**
 * @file lyrics.h
 * @brief LRC 歌词解析（同目录同名 .lrc 文件 → 时间轴 + 文本行）
 *
 * 只做"把文件读成数组"这一件事，不碰界面：界面层（ui/lyrics_ui.c）按当前播放
 * 位置去 lyrics_index_at() 问"现在该高亮第几行"，再滚动列表。
 *
 * 文件格式按 LRC：每行 "[mm:ss.xx]文字"，一行可以挂多个时间标签（副歌复用一行），
 * 其它标签（[ti:] [ar:] [al:] [by:] [offset:]）只用于标题/整体时间偏移。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 按音频文件路径找同目录同名 .lrc 并解析
 *
 * 例如 /sdcard/music/A.mp3 → /sdcard/music/A.lrc（扩展名大小写都试）。
 * 可以在任意任务里调用（内部只做 fopen/fread，不碰 LVGL）。
 *
 * @param audio_path 音频文件完整路径
 * @return ESP_OK 解析出至少一行；ESP_ERR_NOT_FOUND 没有同名 .lrc；
 *         ESP_ERR_INVALID_STATE 文件在但一行有效歌词都没解析出来
 */
esp_err_t lyrics_load(const char *audio_path);

/**
 * @brief 用音频标签里内嵌的歌词文本（ID3 的 USLT/SYLT、M4A 的 ©lyr）
 *
 * 内嵌歌词一般**没有时间轴**（USLT 就是整段散文），所以解析后会把 s_timed 置 false，
 * 界面只把整段列出来、不做高亮与滚动。带时间标签的内嵌文本（部分 SYLT 转写）仍然按 LRC 处理。
 *
 * 如果当前已经有同目录 .lrc 的定时歌词，这里直接忽略内嵌的那份（侧车文件更新更及时）。
 *
 * @param text UTF-8 歌词文本；NULL 或空串时什么都不做
 * @return ESP_OK 用上了；ESP_ERR_NOT_FOUND 被既有定时歌词挡住；ESP_ERR_INVALID_STATE 解析不出东西
 */
esp_err_t lyrics_set_embedded(const char *text);

/** 当前歌词是否带时间轴（内嵌 USLT 这类整段文本是 false） */
bool lyrics_is_timed(void);

/** 清空（换歌前调用；没歌词时也安全） */
void lyrics_clear(void);

/** 当前是否有可用歌词 */
bool lyrics_available(void);

/** 歌词行数 */
int lyrics_count(void);

/** 第 idx 行的文本（NULL 表示越界）；指针在 lyrics_clear() 前一直有效 */
const char *lyrics_line_text(int idx);

/** 第 idx 行的时间（毫秒） */
int64_t lyrics_line_time(int idx);

/**
 * @brief 给定播放位置（毫秒），返回当前应该高亮的行号
 *
 * @return 0 .. lyrics_count()-1；还没到第一行的时间时返回 0（前奏阶段先亮第一行）；
 *         **-1 表示这份歌词没有时间轴**（内嵌 USLT 那种整段文本），界面不做高亮
 */
int lyrics_index_at(int64_t ms);

/** LRC 文件的 [ti:] 标签（没有时返回空串） */
const char *lyrics_title(void);

#ifdef __cplusplus
}
#endif
