/**
 * @file settings_volume_ui.h
 * @brief 设置 → 音量：主音量 + 最大/最小 dB 行程
 *
 * 三项都在 CS43131 的硬件音量寄存器上落地（PCM 音量 0x090001/0x090002），
 * 软件侧不做任何缩放：主音量决定"等级 → dB"，两个端点决定"0~100 级铺在哪段 dB 上"。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 打开音量设置页。
 *
 * @param from_list 从大列表菜单进来的（true）还是从网格菜单进来的（false），
 *                  退出时据此回到上一级。
 */
void settings_volume_ui_show(bool from_list);

/** @brief 关闭并回到上一级菜单（同时把音量/端点落盘）。 */
void settings_volume_ui_hide(void);

/** @brief 当前是否在前台。 */
bool settings_volume_ui_is_visible(void);

/**
 * @brief 处理一次音量按键（由按键任务调用）。
 *
 * 页面前台时把按键喂给"当前选中的那一行"：主音量按 level 走，
 * 最大/最小 dB 按 1dB 走。返回 true 表示这次按键已被本页消费，
 * 调用方不要再走全局音量逻辑。
 *
 * @param delta 正数向上、负数向下（一般传 ±VOLUME_STEP_SHORT）
 */
bool settings_volume_ui_handle_key(int delta);

#ifdef __cplusplus
}
#endif
