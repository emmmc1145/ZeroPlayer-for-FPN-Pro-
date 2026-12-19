/**
 * @file scan_ui.h
 * @brief 音乐扫描页（左滑菜单「音乐扫描」）：扫 music 目录建播放列表，可选同时导出封面
 *
 * 现在的入口只有一条：左滑大列表菜单 → 音乐扫描，退出直接回左滑菜单页。
 * 保留 from_list 参数是为了将来从别处进来时还能指定"回哪一级"。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 打开音乐扫描页（必须在持 LVGL 锁的上下文调用）。
 *  @param from_list true = 从左滑大列表菜单进来，退出直接回左滑菜单页；
 *                   false = 从别处进来，退出回播放设置页 */
void scan_ui_show_from(bool from_list);

/** 打开音乐扫描页（默认当成"从左滑菜单进来"） */
void scan_ui_show(void);

/** 关闭本页，按进来时的入口回上一级 */
void scan_ui_hide(void);

/** 当前是否显示 */
bool scan_ui_is_visible(void);

/** 自测用：直接触发一次扫描（页面已打开时调用） */
void scan_ui_test_scan(void);

#ifdef __cplusplus
}
#endif
