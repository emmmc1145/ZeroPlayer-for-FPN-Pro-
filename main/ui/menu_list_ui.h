/**
 * @file menu_list_ui.h
 * @brief 左滑大列表菜单：播放队列 / 本地音乐 / 设置（竖排大卡片）
 *
 * 与 3×3 网格菜单（ui/menu_ui.c，上划进入）并存：
 *  - 上划 → 3×3 网格菜单
 *  - 左滑 → 本页（大列表）
 * 下滑或右滑返回播放页。
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** 打开大列表菜单（必须在持 LVGL 锁的上下文调用） */
void menu_list_ui_show(void);

/** 关闭大列表菜单，回到播放页 */
void menu_list_ui_hide(void);

/** 当前是否显示 */
bool menu_list_ui_is_visible(void);

#ifdef __cplusplus
}
#endif
