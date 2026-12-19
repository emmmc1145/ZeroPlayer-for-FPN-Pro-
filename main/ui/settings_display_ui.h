/**
 * @file settings_display_ui.h
 * @brief 设置 → 界面：歌词页背景样式（黑色遮罩 / 高斯模糊 / 无）
 *
 * 选中的样式立即生效（歌词页下次 tick 就会换背景图），并写进 NVS 的 `ui/lbg`。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 打开界面设置页。
 *
 * @param from_list 从大列表菜单进来（true）还是从网格菜单进来（false），退出时据此回上一级。
 */
void settings_display_ui_show(bool from_list);

/** @brief 关闭并回到上一级菜单。 */
void settings_display_ui_hide(void);

/** @brief 当前是否在前台。 */
bool settings_display_ui_is_visible(void);

#ifdef __cplusplus
}
#endif
