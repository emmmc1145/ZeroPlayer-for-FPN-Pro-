/* 主菜单页（3×3 网格）
 *
 * 入口是在播放页"上划"，出口是"下滑"或右滑；第一个格子"本地音乐"进歌曲列表页。
 * 布局全部用绝对像素摆位：3 列 × 3 行、格子 124px、间隔 12px，
 * 算下来正好铺满 460 宽的屏（左右各 32px 留白）。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 打开主菜单（调用方需已持 LVGL 锁） */
void menu_ui_show(void);
void menu_ui_usb_screen(void);
void menu_ui_usb_error(void);
void menu_ui_open_startup_page(void);

/** 关闭主菜单并回到播放页（调用方需已持 LVGL 锁） */
void menu_ui_hide(void);

bool menu_ui_is_visible(void);

#ifdef __cplusplus
}
#endif
