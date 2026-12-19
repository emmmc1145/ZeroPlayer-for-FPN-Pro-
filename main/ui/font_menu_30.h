/**
 * @file font_menu_30.h
 * @brief 30px 内置取模黑体（GB2312 6768 字 + ASCII/标点，bpp2 未压缩）
 *
 * 主菜单列表专用的"大一号"字库，直接编进固件（不依赖 SD 卡），
 * 由仓库根目录的 gen_font_menu.js 生成（lv_font_conv，no_compress）。
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const lv_font_t font_menu_30;

#ifdef __cplusplus
}
#endif
