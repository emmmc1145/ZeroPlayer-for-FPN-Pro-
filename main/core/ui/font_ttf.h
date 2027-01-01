/**
 * @file font_ttf.h
 * @brief 从 SD 卡用 FreeType 加载 .ttf 字体（LVGL freetype 字体驱动）
 *
 * 流程：扫描 CONFIG_FONT_TTF_DIR → 挑一个字体文件（优先中文字体）→
 *       lv_freetype_font_create() 生成指定字号的位图字体。
 * 运行前必须已 lv_init() 且持有 lvgl_port_lock。
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "lvgl.h"

/** 加载成功后是否可用 */
bool font_ttf_is_ready(void);

/** 取 24px（CONFIG_FONT_TTF_SIZE）字体，未加载成功时返回 NULL */
const lv_font_t *font_ttf_get(void);
const lv_font_t *font_ttf_get_lyrics(void);

/**
 * @brief 取大一号的标题字体（28px，首次调用时才创建并缓存）
 *
 * 播放页顶部的歌名用。字体未加载成功时返回 NULL，调用方要自己退回 font_ttf_get()
 * 或内置位图字体。必须在持有 LVGL 锁时调用。
 */
const lv_font_t *font_ttf_get_heading(void);

/** 取实际加载的文件完整路径，未加载时返回空串 */
const char *font_ttf_get_path(void);

/** 取实际加载的文件名（不含目录），未加载时返回空串 */
const char *font_ttf_get_file_name(void);

/**
 * @brief 扫描字体目录并加载一个字体
 *
 * 调用者必须持有 LVGL 锁（lvgl_port_lock），因为 freetype 驱动的字形缓存
 * 是 LVGL 全局对象。可重复调用（第二次会先释放上一个字体）。
 *
 * @return ESP_OK 成功；ESP_ERR_NOT_FOUND 目录里没有可用字体；
 *         ESP_FAIL 字体文件打不开/不是有效 TTF。
 */
esp_err_t font_ttf_init(void);
// Read the font before font_ttf_init, outside the LVGL lock.
esp_err_t font_ttf_prepare(void);

/** 释放字体（同样需要持 LVGL 锁） */
void font_ttf_deinit(void);

/**
 * @brief 预热一段 UTF-8 文字里的字形（最多 max_glyphs 个汉字）
 *
 * FreeType 是**现场栅格化**：一个 24px 汉字约 8~10ms，一次画一屏汉字就是 1 秒级顿挫。
 * 这个函数把字形提前栅格进 LVGL 的 freetype 字形缓存（`lv_font_get_glyph_dsc()` 会走到
 * `freetype_glyph_create_cb()` → `FT_Load_Glyph` → 位图进缓存），之后再画就是纯拷贝。
 * 每次只处理少量字（每拍 3 个 ≈ 25ms），调用方用自己的定时器分批喂。
 *
 * @param text       待预热的 UTF-8 字符串（可为 NULL）
 * @param max_glyphs 本次最多预热几个字符
 * @return 实际吃掉的**字节数**；0 表示这段文字已经处理完（或字体没加载）
 */
int font_ttf_prewarm(const char *text, int max_glyphs);
