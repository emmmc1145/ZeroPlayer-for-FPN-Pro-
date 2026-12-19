/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * online_ui.h -- 在线音乐页（搜索 → 流播或复用缓存）
 */

#pragma once

#include <stdbool.h>
#include "ui/player_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 打开在线音乐页（独立屏幕；进入时停掉本地播放并释放解码资源） */
void online_ui_show(void);

/**
 * @brief 从在线播放页返回列表：把本页重新挂回前台（不重建、不重新搜索）
 *
 * 与 online_ui_show() 的区别：show 是"从菜单进来"，会重新建页并停本地播放；
 * reopen 只是把还活着的列表页切回前台，保持搜索结果与滚动位置。
 */
void online_ui_reopen(void);
bool online_ui_has_track(void);
bool online_ui_switching(void);
bool online_ui_handle_action(player_ui_action_t action);

/** 关闭并回到播放页 */
void online_ui_hide(void);
void online_ui_debug_search(const char *kw);
/** 临时调试：直接播放在线结果里的第 idx 首 */
void online_ui_debug_play(int idx);

/** 当前是否在线音乐页在前台 */
bool online_ui_list_visible(void);
bool online_ui_is_visible(void);

#ifdef __cplusplus
}
#endif
