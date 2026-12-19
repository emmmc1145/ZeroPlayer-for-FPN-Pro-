/**
 * @file list_ui.h
 * @brief 歌曲列表页：控制页左滑进入，顶部「文件夹 / 歌单」两个页签
 *
 * 数据全部来自 music_player（目录扫描在开机时就做完了），本模块只负责显示与点击。
 * 所有函数都必须在持 LVGL 锁的上下文里调用。
 */
#pragma once

#include <stdbool.h>

/** 从哪儿进的列表页：决定左上返回键回哪一级 */
typedef enum {
    LIST_ORIGIN_PLAYER = 0,  /**< 控制页左滑进来：返回回播放页 */
    LIST_ORIGIN_GRID_MENU,   /**< 3×3 主菜单进来：返回回主菜单 */
    LIST_ORIGIN_LIST_MENU,   /**< 大列表菜单进来：返回回大列表 */
} list_origin_t;

/** 显示歌曲列表页
 *
 * @param cover_src 背景用的封面图（可为 NULL，退化成纯色背景）
 */
void list_ui_show(const void *cover_src);

/** 同上，但记住从哪一级菜单进来，返回键据此回退 */
void list_ui_show_from(const void *cover_src, list_origin_t origin);

/** 显示播放队列页：与歌单同样的列表，但直接停在正在播放的那一首
 *
 * 用法同 list_ui_show()，同样必须在持 LVGL 锁的上下文调用。
 */
void list_ui_show_queue(void);

/** 同上，但记住从哪一级菜单进来 */
void list_ui_show_queue_from(list_origin_t origin);

/** 关闭歌曲列表页（回到播放页） */
/** 后台预建列表页（不显示）：进入播放器后调用，左滑进来时直接上屏 */
void list_ui_prebuild(void);

/** 同上，但推迟 700ms 再做（开机首帧不受影响） */
void list_ui_prebuild_soon(void);

/** 曲目列表变了（重新扫描）：作废后台预建的页面 */
void list_ui_invalidate(void);

void list_ui_hide(void);

/** 列表页当前是否显示 */
bool list_ui_is_visible(void);

/* 临时基准：连续滚动 10 次并打印每次的整帧耗时（验证性能用，正式版可删） */
void list_ui_bench(void);

/* 临时：程序化翻一页，验证 scroll_dir=NONE 下 scroll_by 是否生效 */
void list_ui_test_page(void);
