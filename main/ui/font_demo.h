/**
 * @file font_demo.h
 * @brief FreeType + SD 卡字体的演示页
 */
#pragma once

#include "lvgl.h"

/**
 * @brief 建一个新屏幕并切过去，用 ttf 字体显示 24px 文字
 *
 * 调用者必须持有 LVGL 锁。字体为 NULL 时页面只显示失败提示。
 *
 * @param font FreeType 字体（font_ttf_get() 的返回值）
 * @param file_name 字体文件名（显示在页面上，可为 NULL）
 */
void font_demo_show(const lv_font_t *font, const char *file_name);

/** 删除演示页（回到原来界面时用），需持 LVGL 锁 */
void font_demo_destroy(void);
