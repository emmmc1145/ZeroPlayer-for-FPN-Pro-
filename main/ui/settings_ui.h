/**
 * @file settings_ui.h
 * @brief 播放设置页（网格菜单的「设置」格）：音量 / 界面，下滑或点返回箭头回菜单
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 打开播放设置页（必须在持 LVGL 锁的上下文调用）——退出时回网格菜单 */
void settings_ui_show_quick(void);
void settings_ui_show(void);

/** 打开播放设置页，并指定退出时回哪一级菜单
 *
 * @param from_list true = 从"大列表菜单"进来，退出回大列表；false = 回网格菜单
 */
void settings_ui_show_from(bool from_list);

/** 关闭播放设置页，回到上一级菜单 */
void settings_ui_hide(void);

/** 播放设置页当前是否显示 */
bool settings_ui_is_visible(void);

#ifdef __cplusplus
}
#endif

/** 本次播放设置页是从大列表菜单进来的（true）还是网格菜单（false） */
bool settings_ui_was_from_list(void);
