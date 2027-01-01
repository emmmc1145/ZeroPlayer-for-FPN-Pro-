/**
 * @file list_ui.c
 * @brief 本地音乐列表（虚拟列表）+ 长按多选加入播放列表
 *
 * 结构：顶部一行标题（本地音乐 / 播放列表），下面整块是虚拟列表。
 *  - 点文件夹行进入该目录；目录里第一行是"← 返回文件夹"
 *  - 点曲目行直接起播
 *  - 长按曲目行进入多选：标题变成"已选 N 首"，右上"全选/全不选"，
 *    底部出现"确定加入播放列表"；选中的卡片换底色
 *  - 从菜单"播放列表"进来时列的是播放列表里的曲目（顺序即播放顺序）
 */
#include "ui/list_ui.h"

#include <stdio.h>
#include <string.h>

#include "core/music/music_player.h"
#include "core/ui/font_ttf.h"
#include "core/ui/glyph_prewarm.h"
#include "core/ui/lvgl_port.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "ui/font_menu_30.h"
#include "ui/menu_list_ui.h"
#include "ui/menu_ui.h"
#include "ui/player_ui.h"
#include "ui/virtual_list.h"

static const char *TAG = "list_ui";

#define SCR_W       460
#define SCR_H       460
#define HEAD_H      62
#define BOTTOM_H    64
#define BAND_X      ((SCR_W - ROW_W) / 2)
#define BAND_Y      HEAD_H

#define ROW_W       412
#define ROW_H       64
#define ROW_GAP     10
#define ITEM_H      (ROW_H + ROW_GAP) /* 74：卡片 64 + 间隙 10 */
#define ROW_RADIUS  UI_THEME(14, 24)

#define MARQUEE_DURATION_MS 14000 /* 滚一趟 14 秒：慢一点好读 */
#define CONFIRM_TIP_MS      1500  /* "已加入 N 首"提示停留时间 */

#include "ui/music_palette.h"
#define COLOR_BG        MUSIC_BG
#define COLOR_ROW_BG    MUSIC_SURFACE
#define COLOR_ACCENT    MUSIC_PRIMARY
#define COLOR_TEXT      MUSIC_WHITE
#define COLOR_DIM       MUSIC_MUTED
#define COLOR_DIM_HINT  MUSIC_MUTED
#define COLOR_BAR_BG    MUSIC_SELECTED
#define ROW_PAD         16
#define MARK_W          48

#define FOLDER_NONE (-2) /* 全部曲目 */
#define FOLDER_ROOT (-1) /* 只看根目录 */

#define ITEM_MAX (MUSIC_MAX_TRACKS + 1)
#define SEEK_HEIGHT 32

_Static_assert(ITEM_MAX * ITEM_H <= LV_COORD_MAX, "Enable LV_USE_LARGE_COORD");

typedef enum {
    IT_TRACK = 0,
    IT_DIR,
    IT_ROOT,
    IT_BACK,
} item_kind_t;

typedef struct {
    uint8_t kind;
    int16_t idx; /* 曲目下标 / 目录下标 / 根目录用 -1 */
    char number[6];
} list_item_t;

static lv_obj_t *s_scr;
static lv_obj_t *s_back;      /* 左上返回键（常态显示） */
static lv_obj_t *s_head_title;
static lv_obj_t *s_head_left;
static lv_obj_t *s_head_right;
static lv_obj_t *s_confirm;  /* 底部"确定加入播放列表"条 */
static lv_obj_t *s_vlist;
static lv_obj_t *s_seek;
static lv_obj_t *s_thumb;
static int s_restore_y = -1;
static lv_obj_t *s_empty;

static list_item_t *s_items; /* PSRAM，见 items_ensure() */
static int s_item_count;

static bool s_visible;
static bool s_queue_mode; /* 从"播放列表"进来：按播放列表顺序列曲目 */
static list_origin_t s_origin = LIST_ORIGIN_PLAYER; /* 左上返回键回哪一级 */
static int s_filter = FOLDER_NONE;
static bool s_marquee_on = true;
static bool s_scrolling; /* 列表正在滑动：此时暂停跑马灯，SCROLL_END 立刻恢复 */
static lv_timer_t *s_rebuild_timer;
static lv_timer_t *s_tip_timer;

/* 多选：按曲目下标记录，跨目录保持 */
static uint8_t *s_sel;
/* 同一份选择翻成"按行下标"给虚拟列表上色（行号≠曲目号：子目录视图里对不上） */
static uint8_t *s_item_sel;
static int s_sel_count;
static bool s_select_mode;

static void rebuild_list(void);
static const lv_font_t *row_font(void);
static void marquee_apply(bool run);
static void on_selected(uint32_t index, void *user_data);
static void on_long_press(uint32_t index, void *user_data);
static void list_scroll_begin_cb(lv_event_t *e);
static void list_scroll_end_cb(lv_event_t *e);
static void screen_pressed_cb(lv_event_t *e);
static void screen_released_cb(lv_event_t *e);
static void update_header(void);
static void go_back(void);
static void back_clicked_cb(lv_event_t *e);

/* ------------------------------ 基础 ------------------------------ */

static const lv_font_t *row_font(void)
{
    const lv_font_t *f = font_ttf_get();
    if (f != NULL) {
        return f;
    }
    return &font_menu_30;
}

static void items_ensure(void)
{
    if (s_items == NULL) {
        size_t bytes = ITEM_MAX * sizeof(*s_items) + MUSIC_MAX_TRACKS + ITEM_MAX;
        s_items = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_items) return;
        s_sel = (uint8_t *)(s_items + ITEM_MAX);
        s_item_sel = s_sel + MUSIC_MAX_TRACKS;
    }
}

static void item_set(list_item_t *item, uint8_t kind, int index)
{
    item->kind = kind;
    item->idx = index;
    item->number[0] = 0;
}

/* ------------------------------ 多选 ------------------------------ */

/** 当前视图里"可选曲目"的条数（全选用） */
static int selectable_count(void)
{
    int n = 0;
    for (int i = 0; i < s_item_count; i++) {
        if (s_items[i].kind == IT_TRACK) {
            n++;
        }
    }
    return n;
}

/** 当前视图里已勾上的曲目数 */
static int selected_in_view(void)
{
    int n = 0;
    for (int i = 0; i < s_item_count; i++) {
        if (s_items[i].kind == IT_TRACK && s_items[i].idx >= 0 &&
            s_items[i].idx < MUSIC_MAX_TRACKS && s_sel[s_items[i].idx]) {
            n++;
        }
    }
    return n;
}

static void clear_selection(void)
{
    if (s_sel) memset(s_sel, 0, MUSIC_MAX_TRACKS);
    s_sel_count = 0;
}

/** 把"按曲目下标"的选择状态翻成"按行下标"
 *
 * 虚拟列表按行下标问"这一行选没选"，而 s_sel[] 是按曲目下标记的：
 * 子目录视图里第 3 行可能是第 17 首，直接用曲目号去问就把底色刷到别的行上了。 */
static void sync_item_sel(void)
{
    if (s_items == NULL) {
        return;
    }
    for (int i = 0; i < s_item_count && i < ITEM_MAX; i++) {
        const int t = s_items[i].idx;
        const bool picked = (s_items[i].kind == IT_TRACK) && t >= 0 &&
                            t < MUSIC_MAX_TRACKS && (s_sel[t] != 0);
        s_item_sel[i] = picked ? 1 : 0;
    }
}

static void refresh_selection(void)
{
    sync_item_sel();
    if (s_vlist != NULL) {
        virtual_list_set_select(s_vlist, s_select_mode, s_item_sel);
    }
    update_header();
}

static void toggle_track(int track_idx)
{
    if (track_idx < 0 || track_idx >= MUSIC_MAX_TRACKS) {
        return;
    }
    s_sel[track_idx] = s_sel[track_idx] ? 0 : 1;
    s_sel_count += s_sel[track_idx] ? 1 : -1;
    if (s_sel_count < 0) {
        s_sel_count = 0;
    }
}

static void enter_select_mode(int track_idx)
{
    if (!s_select_mode) {
        s_select_mode = true;
        s_sel_count = 0;
        if (s_sel) memset(s_sel, 0, MUSIC_MAX_TRACKS);
        ESP_LOGI(TAG, "进入多选模式");
    }
    toggle_track(track_idx);
    if (s_vlist) s_restore_y = lv_obj_get_scroll_y(s_vlist);
    rebuild_list();   /* 底部要腾出"确定"条的高度 */
}

static void exit_select_mode(void)
{
    if (!s_select_mode) {
        return;
    }
    s_select_mode = false;
    clear_selection();
    if (s_vlist) s_restore_y = lv_obj_get_scroll_y(s_vlist);
    rebuild_list();
    ESP_LOGI(TAG, "退出多选模式");
}

/** 确定：本地音乐里是"加入播放列表"，播放列表里是"移出播放列表" */
static esp_err_t confirm_selection(void)
{
    if (!s_sel_count) return ESP_ERR_INVALID_ARG;
    if (music_player_library_incomplete()) {
        lv_label_set_text(s_head_title, "请先完整扫描");
        return ESP_ERR_INVALID_STATE;
    }
    int *picked = heap_caps_malloc(s_sel_count * sizeof(*picked), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!picked) {
        lv_label_set_text(s_head_title, "内存不足");
        return ESP_ERR_NO_MEM;
    }
    int n = 0;
    for (int i = 0; i < MUSIC_MAX_TRACKS; i++) {
        if (s_sel[i]) {
            picked[n++] = i;
        }
    }
    esp_err_t result = s_queue_mode ? music_player_playlist_remove(picked, n)
                                    : music_player_playlist_append(picked, n);
    heap_caps_free(picked);
    exit_select_mode();
    return result;
}

/* ------------------------------ 头部 ------------------------------ */

static void update_header(void)
{
    if (s_head_title == NULL) {
        return;
    }
    char text[64];
    if (s_select_mode) {
        snprintf(text, sizeof(text), "已选 %d 首", s_sel_count);
        lv_label_set_text(s_head_title, text);
        lv_obj_set_hidden(s_back, true); /* 这个位置让给"取消" */
        lv_obj_set_hidden(s_head_left, false);
        lv_obj_set_hidden(s_head_right, false);
        const bool all = (selectable_count() > 0 && selected_in_view() == selectable_count());
        lv_label_set_text(s_head_right, all ? "全不选" : "全选");
        if (s_confirm != NULL) {
            lv_obj_set_hidden(s_confirm, false);
            lv_obj_t *ct = lv_obj_get_child(s_confirm, 0);
            if (ct != NULL) {
                lv_label_set_text(ct, s_queue_mode ? "确定从播放列表移除"
                                                   : "确定加入播放列表");
            }
        }
    } else {
        int count = s_filter != FOLDER_NONE ? s_item_count - 1 : s_item_count;
        lv_label_set_text_fmt(s_head_title, "%s · %d%s", s_queue_mode ? "播放列表" : "本地音乐",
                              count < 0 ? 0 : count, music_player_library_incomplete() ? "+" : "");
        lv_obj_set_hidden(s_back, false);
        lv_obj_set_hidden(s_head_left, true);
        lv_obj_set_hidden(s_head_right, true);
        if (s_confirm != NULL) {
            lv_obj_set_hidden(s_confirm, true);
        }
    }
}

static void tip_restore_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    s_tip_timer = NULL;
    update_header();
}

/** 收拾页面状态（停定时器、清多选、复位手势），不负责切屏 */
static void teardown(void)
{
    s_visible = false;
    s_queue_mode = false;
    s_select_mode = false;
    clear_selection();

    marquee_apply(false);
    s_scrolling = false;
    if (s_rebuild_timer != NULL) {
        lv_timer_delete(s_rebuild_timer);
        s_rebuild_timer = NULL;
    }
    if (s_tip_timer != NULL) {
        lv_timer_delete(s_tip_timer);
        s_tip_timer = NULL;
    }
    lvgl_port_reset_gesture();
}

/** 左上返回键：按进来时的入口退回上一级，而不是一律回播放页 */
static void go_back(void)
{
    if (!s_visible) {
        return;
    }
    const list_origin_t origin = s_origin;
    teardown();
    lvgl_port_set_swipe_cb(NULL);
    if (origin == LIST_ORIGIN_GRID_MENU) {
        menu_ui_show();
    } else if (origin == LIST_ORIGIN_LIST_MENU) {
        menu_list_ui_show();
    } else {
        player_ui_resume();
    }
}

static void back_clicked_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    go_back();
}

static void head_left_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    exit_select_mode();
}

static void head_right_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    const bool all = (selectable_count() > 0 && selected_in_view() == selectable_count());
    for (int i = 0; i < s_item_count; i++) {
        if (s_items[i].kind != IT_TRACK) {
            continue;
        }
        const int t = s_items[i].idx;
        if (t < 0 || t >= MUSIC_MAX_TRACKS) {
            continue;
        }
        s_sel[t] = all ? 0 : 1;
    }
    s_sel_count = 0;
    for (int i = 0; i < MUSIC_MAX_TRACKS; i++) {
        s_sel_count += s_sel[i] ? 1 : 0;
    }
    refresh_selection();
    ESP_LOGI(TAG, "多选：%s（当前视图 %d 首）", all ? "全不选" : "全选", selectable_count());
}

static void confirm_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    if (!s_sel_count) return;
    const int before = music_player_playlist_count();
    esp_err_t result = confirm_selection();
    if (!s_select_mode && s_head_title != NULL) {
        const int after = music_player_playlist_count();
        int n = s_queue_mode ? before - after : after - before;
        char text[64];
        if (result != ESP_OK) snprintf(text, sizeof(text), "歌单保存失败");
        else snprintf(text, sizeof(text), s_queue_mode ? "已移除 %d 首" : "已加入 %d 首", n);
        lv_label_set_text(s_head_title, text);
        if (s_tip_timer != NULL) {
            lv_timer_delete(s_tip_timer);
        }
        s_tip_timer = lv_timer_create(tip_restore_cb, CONFIRM_TIP_MS, NULL);
        if (s_tip_timer) lv_timer_set_repeat_count(s_tip_timer, 1);
    }
}

/* ------------------------------ 屏幕 ------------------------------ */

static void make_head_label(lv_obj_t **out, const char *text, lv_align_t align,
                            lv_coord_t x_ofs)
{
    lv_obj_t *l = lv_label_create(s_scr);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font_ttf_get_heading() ? font_ttf_get_heading() : row_font(), 0);
    lv_obj_set_style_text_color(l, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(l, align, x_ofs, 16);
    *out = l;
}

static void seek_scroll(lv_event_t *event)
{
    if (!s_vlist || lv_obj_has_flag(s_seek, LV_OBJ_FLAG_HIDDEN)) return;
    int range = s_item_count * ITEM_H - lv_obj_get_height(s_vlist);
    int travel = lv_obj_get_height(s_seek) - SEEK_HEIGHT;
    if (range <= 0 || travel <= 0) return;
    int offset = lv_obj_get_scroll_y(s_vlist);
    int top = (int)((int64_t)offset * travel / range);
    if (lv_obj_get_y(s_thumb) != top) lv_obj_set_y(s_thumb, top);
}

static void seek_touch(lv_event_t *event)
{
    if (!s_vlist) return;
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        s_scrolling = false;
        marquee_apply(true);
        return;
    }
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING) return;
    lv_indev_t *input = lv_indev_get_act();
    if (!input) return;
    lv_point_t point;
    lv_indev_get_point(input, &point);
    int travel = lv_obj_get_height(s_seek) - SEEK_HEIGHT;
    if (travel <= 0) return;
    int offset = LV_CLAMP(0, point.y - BAND_Y - SEEK_HEIGHT / 2, travel);
    int range = s_item_count * ITEM_H - lv_obj_get_height(s_vlist);
    lv_obj_scroll_to_y(s_vlist, (int)((int64_t)offset * range / travel), LV_ANIM_OFF);
}

static void ensure_screen(void)
{
    if (s_scr != NULL) {
        return;
    }
    s_scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_scr);
    lv_obj_set_size(s_scr, SCR_W, SCR_H);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr, false);

    /* 左上返回键：任何模式下都在（多选时和"取消"并排，取消在它右边一格会挤，
       所以多选时把返回键藏起来，"取消"占这个位置） */
    s_back = lv_label_create(s_scr);
    lv_label_set_text(s_back, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(s_back, &lv_font_montserrat_24, 0);
    lv_obj_align(s_back, LV_ALIGN_TOP_LEFT, 18, 16);
    lv_obj_set_clickable(s_back, true);
    lv_obj_set_ext_click_area(s_back, 20);
    lv_obj_add_event_cb(s_back, back_clicked_cb, LV_EVENT_CLICKED, NULL);

    /* 标题（居中）：本地音乐 / 播放列表 / 已选 N 首 */
    s_head_title = lv_label_create(s_scr);
    lv_label_set_text(s_head_title, "本地音乐");
    lv_obj_set_style_text_font(s_head_title, font_ttf_get_heading() ? font_ttf_get_heading() : row_font(), 0);
    lv_obj_align(s_head_title, LV_ALIGN_TOP_MID, 0, 14);

    /* 左上"取消" / 右上"全选"：只在多选模式显示 */
    make_head_label(&s_head_left, "取消", LV_ALIGN_TOP_LEFT, 18);
    make_head_label(&s_head_right, "全选", LV_ALIGN_TOP_RIGHT, -18);
    lv_obj_set_clickable(s_head_left, true);
    lv_obj_set_clickable(s_head_right, true);
    lv_obj_set_ext_click_area(s_head_left, 16);
    lv_obj_set_ext_click_area(s_head_right, 16);
    lv_obj_add_event_cb(s_head_left, head_left_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(s_head_right, head_right_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_hidden(s_head_left, true);
    lv_obj_set_hidden(s_head_right, true);

    s_seek = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_seek);
    lv_obj_set_pos(s_seek, SCR_W - 15, BAND_Y);
    lv_obj_set_width(s_seek, 5);
    lv_obj_set_ext_click_area(s_seek, 12);
    lv_obj_set_scrollable(s_seek, false);
    lv_obj_add_flag(s_seek, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_set_style_bg_opa(s_seek, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(s_seek, seek_touch, LV_EVENT_ALL, NULL);
    s_thumb = lv_obj_create(s_seek);
    lv_obj_remove_style_all(s_thumb);
    lv_obj_set_size(s_thumb, 5, SEEK_HEIGHT);
    lv_obj_set_clickable(s_thumb, false);
    lv_obj_set_scrollable(s_thumb, false);
    lv_obj_set_style_bg_opa(s_thumb, LV_OPA_COVER, 0);
    lv_obj_set_hidden(s_seek, true);

    /* 空态提示（有内容时隐藏） */
    s_empty = lv_label_create(s_scr);
    lv_label_set_text(s_empty, "（这里没有歌）");
    lv_obj_set_style_text_font(s_empty, row_font(), 0);
    lv_obj_align(s_empty, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_hidden(s_empty, true);

    /* 底部"确定加入播放列表"条：只在多选模式显示 */
    s_confirm = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_confirm);
    lv_obj_set_size(s_confirm, SCR_W, BOTTOM_H);
    lv_obj_align(s_confirm, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_opa(s_confirm, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_confirm, 0, 0);
    lv_obj_set_scrollable(s_confirm, false);
    lv_obj_set_clickable(s_confirm, true);
    lv_obj_add_event_cb(s_confirm, confirm_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ct = lv_label_create(s_confirm);
    lv_label_set_text(ct, "确定加入播放列表");
    lv_obj_set_style_text_font(ct, font_ttf_get_heading() ? font_ttf_get_heading() : row_font(), 0);
    lv_obj_center(ct);
    lv_obj_set_hidden(s_confirm, true);

    /* 一按下就停跑马灯（只注册一次，别在 show 里重复注册） */
    lv_obj_add_event_cb(s_scr, screen_pressed_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_scr, screen_released_cb, LV_EVENT_RELEASED, NULL);
}

/* ------------------------------ 数据 ------------------------------ */

/**
 * 按当前模式生成行数据
 *  - 播放列表模式：按播放列表顺序列曲目
 *  - 根视图：目录在前、全部曲目在后
 *  - 某个目录：首行"← 返回文件夹"，然后该目录下的曲目
 */
static int build_items(void)
{
    items_ensure();
    if (s_items == NULL) {
        return 0;
    }

    int n = 0;

    if (s_queue_mode) {
        const int total = music_player_playlist_count();
        for (int pos = 0; pos < total && n < ITEM_MAX; pos++) {
            const int t = music_player_playlist_at(pos);
            if (t < 0) {
                continue;
            }
            item_set(&s_items[n++], IT_TRACK, t);
        }
        return n;
    }

    if (s_filter == FOLDER_NONE) {
        /* 第一层只列文件夹（root 有歌才出现），点进去才看得到歌 */
        if (music_player_folder_track_count(FOLDER_ROOT) > 0 && n < ITEM_MAX) {
            item_set(&s_items[n++], IT_ROOT, FOLDER_ROOT);
        }
        const int folders = music_player_folder_count();
        for (int i = 0; i < folders && n < ITEM_MAX; i++) {
            const int cnt = music_player_folder_track_count(i);
            if (cnt <= 0) {
                continue; /* 空目录不列，免得点进去一片空白 */
            }
            item_set(&s_items[n++], IT_DIR, i);
        }
        /* 卡上一个子目录都没有（歌全在根目录）：没有文件夹可进，直接列歌，
           否则这一页会是空的、点不进去也放不了 */
        if (n == 0) {
            const int tracks = music_player_track_count();
            for (int i = 0; i < tracks && n < ITEM_MAX; i++) {
                item_set(&s_items[n++], IT_TRACK, i);
            }
        }
    } else {
        if (n < ITEM_MAX) {
            item_set(&s_items[n++], IT_BACK, FOLDER_NONE);
        }
        const int tracks = music_player_track_count();
        for (int i = 0; i < tracks && n < ITEM_MAX; i++) {
            if (music_player_track_folder(i) != s_filter) {
                continue;
            }
            item_set(&s_items[n++], IT_TRACK, i);
        }
    }
    return n;
}

/* ------------------------------ 虚拟列表回调 ------------------------------ */

static void bind_row(virtual_list_cell_t *cell, uint32_t index,
                     const void *item, void *user_data)
{
    (void)user_data;
    const list_item_t *it = (const list_item_t *)item;
    if (cell == NULL || cell->text == NULL || it == NULL) {
        return;
    }

    /* 每次复用行槽都重设标记，避免旧的播放符号跟着滚动。 */
    const bool accent = it->kind == IT_TRACK && it->idx == music_player_current();
    const bool folder = it->kind == IT_DIR || it->kind == IT_ROOT;
    lv_obj_set_style_text_color(cell->icon, lv_color_hex(accent ? MUSIC_PRIMARY :
                                folder ? MUSIC_SECONDARY : MUSIC_MUTED), 0);
    if (it->kind == IT_TRACK && !it->number[0]) {
        uint16_t number = (uint16_t)(index + (s_items[0].kind == IT_BACK ? 0 : 1));
        snprintf(s_items[index].number, sizeof(it->number), "%02u", (unsigned)number);
    }
    lv_label_set_text_static(cell->icon, accent ? LV_SYMBOL_AUDIO : folder ? LV_SYMBOL_DIRECTORY :
                             it->kind == IT_BACK ? LV_SYMBOL_LEFT : it->number);
    if (it->kind == IT_DIR) {
        lv_label_set_text_fmt(cell->text, "%s  %d 首", music_player_folder_name(it->idx),
                              music_player_folder_track_count(it->idx));
    } else {
        const char *title = it->kind == IT_BACK ? "返回文件夹" : it->kind == IT_ROOT ? "root" :
                            music_player_track_name(it->idx);
        lv_label_set_text_static(cell->text, title ? title : "");
    }

    /* 正在播的那首用强调色；多选模式下勾中的用亮白，未勾的用普通白 */
    lv_color_t color = lv_color_hex(accent ? COLOR_ACCENT : COLOR_TEXT);
    if (it->kind == IT_BACK) {
        color = lv_color_hex(COLOR_DIM);
    }
    lv_obj_set_style_text_color(cell->text, color, 0);

}

/* ------------------------------ 重建 ------------------------------ */

static void rebuild_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    s_rebuild_timer = NULL;
    if (s_scr != NULL) {
        rebuild_list();
    }
}

/** 推迟一拍重建：点击回调里直接删列表会让 LVGL 继续访问已删对象 */
static void schedule_rebuild(void)
{
    if (s_rebuild_timer != NULL) {
        lv_timer_reset(s_rebuild_timer);
        return;
    }
    s_rebuild_timer = lv_timer_create(rebuild_cb, 40, NULL);
    lv_timer_set_repeat_count(s_rebuild_timer, 1);
}

static void rebuild_list(void)
{
    if (s_scr == NULL) {
        return;
    }
    s_scrolling = false;
    marquee_apply(false);

    if (s_vlist != NULL) {
        lv_obj_delete(s_vlist);
        s_vlist = NULL;
    }

    const lv_coord_t band_h =
        (lv_coord_t)(SCR_H - HEAD_H - (s_select_mode ? BOTTOM_H : 0));

    int restore_y = s_restore_y;
    s_restore_y = -1;
    lv_obj_set_hidden(s_seek, true);
    s_item_count = build_items();

    if (s_item_count == 0) {
        lv_label_set_text(s_empty, !s_items ? "内存不足" : s_queue_mode ? "播放列表是空的\n去本地音乐里长按添加"
                                                : "（这里没有歌）");
        lv_obj_set_hidden(s_empty, false);
        update_header();
        return;
    }
    lv_obj_set_hidden(s_empty, true);

    virtual_list_cfg_t cfg = {
        .font = row_font(),
        .icon_font = &lv_font_montserrat_20,
        .icon_width = s_item_count >= 1000 ? 80 : s_item_count >= 100 ? 56 : MARK_W,
        .marquee_ms = MARQUEE_DURATION_MS,
        .w = ROW_W,
        .h = band_h,
        .item_height = ITEM_H,
        .row_height = ROW_H,
        .row_radius = ROW_RADIUS,
        .pad_left = ROW_PAD,
        .pad_right = ROW_PAD,
        .row_bg = COLOR_ROW_BG,
    };

    s_vlist = virtual_list_create(s_scr, &cfg, (uint32_t)s_item_count,
                                  s_items, sizeof(list_item_t), bind_row, NULL);
    if (s_vlist != NULL) {
        lv_obj_set_pos(s_vlist, BAND_X, BAND_Y);
        if (s_item_count >= 30) {
            lv_obj_set_scrollbar_mode(s_vlist, LV_SCROLLBAR_MODE_OFF);
            lv_obj_set_height(s_seek, band_h);
            lv_obj_set_y(s_thumb, 0);
            lv_obj_set_hidden(s_seek, false);
            lv_obj_add_event_cb(s_vlist, seek_scroll, LV_EVENT_SCROLL, NULL);
        }
        virtual_list_set_selected_cb(s_vlist, on_selected);
        virtual_list_set_long_press_cb(s_vlist, on_long_press);
        if (s_select_mode) {
            sync_item_sel();
            virtual_list_set_select(s_vlist, true, s_item_sel);
        }
        lv_obj_add_event_cb(s_vlist, list_scroll_begin_cb, LV_EVENT_SCROLL_BEGIN, NULL);
        lv_obj_add_event_cb(s_vlist, list_scroll_end_cb, LV_EVENT_SCROLL_END, NULL);

        /* 播放列表模式：定位到正在播的那首 */
        lv_obj_update_layout(s_vlist);
        if (restore_y >= 0) {
            lv_obj_scroll_to_y(s_vlist, restore_y, LV_ANIM_OFF);
        } else if (s_queue_mode) {
            const int cur = music_player_current();
            const int pos = music_player_playlist_pos_of(cur);
            if (pos >= 0 && pos < s_item_count) {
                virtual_list_set_selected(s_vlist, pos);
                virtual_list_scroll_to_index(s_vlist,
                                             (pos > 0) ? (uint32_t)(pos - 1) : 0u,
                                             LV_ANIM_OFF);
            }
        }
    }

    update_header();
    /* 播放列表模式的定位是 ANIM_OFF 的 scroll_by，会发一对 BEGIN/END(NULL)：
       BEGIN 把 s_scrolling 置上了，这里要清掉，否则之后松手不会恢复跑马灯 */
    s_scrolling = false;
    marquee_apply(true);
}

/* ------------------------------ 点击 / 长按 ------------------------------ */

static void on_selected(uint32_t index, void *user_data)
{
    (void)user_data;
    if (s_items == NULL || index >= (uint32_t)s_item_count) {
        return;
    }
    const list_item_t *it = &s_items[index];

    /* 滑动过就不算点击 */
    if (lvgl_port_touch_moved()) {
        return;
    }

    switch (it->kind) {
    case IT_TRACK:
        if (s_select_mode) {
            toggle_track(it->idx);
            refresh_selection();
        } else {
            list_ui_hide();
            music_player_post_play(it->idx);
        }
        break;

    case IT_DIR:
        s_filter = it->idx;
        schedule_rebuild();
        break;

    case IT_ROOT:
        s_filter = FOLDER_ROOT;
        schedule_rebuild();
        break;

    case IT_BACK:
        s_filter = FOLDER_NONE;
        schedule_rebuild();
        break;

    default:
        break;
    }
}

/** 长按曲目行：进入多选并勾上这一首 */
static void on_long_press(uint32_t index, void *user_data)
{
    (void)user_data;
    if (s_items == NULL || index >= (uint32_t)s_item_count) {
        return;
    }
    const list_item_t *it = &s_items[index];
    if (it->kind != IT_TRACK) {
        return;
    }
    enter_select_mode(it->idx);
}

/* ------------------------------ 跑马灯 ------------------------------ */

static void marquee_apply(bool run)
{
    if (s_vlist == NULL) {
        return;
    }
    s_marquee_on = run;
    virtual_list_set_marquee(s_vlist, run);
}

static void list_scroll_begin_cb(lv_event_t *e)
{
    (void)e;
    s_scrolling = true;
    marquee_apply(false);
}

static void list_scroll_end_cb(lv_event_t *e)
{
    /* LVGL 8.4 开惯性后，松手滑行期间每个减速节拍都会走一次
       lv_obj_scroll_by(ANIM_OFF)：成对发 SCROLL_BEGIN(NULL)/SCROLL_END(NULL)。
       真正的"列表已静止"是 _lv_indev_scroll_throw_handler 收尾时带 indev
       参数发的 SCROLL_END（lv_indev_scroll.c:206），只认这一种。 */
    if (lv_event_get_param(e) == NULL) {
        return;
    }
    s_scrolling = false;
    if (s_visible) {
        marquee_apply(true); /* 列表静止：立刻恢复横向滚动 */
    }
}

static void screen_pressed_cb(lv_event_t *e)
{
    (void)e;
    /* 按住不动（还没滑）也先停跑马灯，免得手指压着字还在跑 */
    marquee_apply(false);
}

static void screen_released_cb(lv_event_t *e)
{
    (void)e;
    /* 如果这是滑动结束，SCROLL_END 也会恢复一次；状态相同会被拦住 */
    if (s_visible && !s_scrolling) {
        marquee_apply(true);
    }
}

static void list_swipe_cb(lv_dir_t dir)
{
    /* 列表页属于"设置类"页面：左滑不再把人送进控制页，离开只能按左上返回键。
       本页上下滑都是滚动列表（列表上移/下移），不能当返回手势：
       否则惯性和滑动稍大就会被判成"下滑返回"。多选时左右滑只退多选。 */
    if (s_select_mode) {
        if (dir == LV_DIR_LEFT || dir == LV_DIR_RIGHT) {
            exit_select_mode();
        }
        return;
    }
    if (dir == LV_DIR_RIGHT) {
        go_back();
    }
}

/* ------------------------------ 对外接口 ------------------------------ */

bool list_ui_is_visible(void)
{
    return s_visible;
}

/** 真正的上屏动作：queue = 列播放列表 / 否则列本地曲库 */
static void show_common(bool queue, list_origin_t origin)
{
    ensure_screen();
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_text_color(s_back, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_text_color(s_head_title, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_set_style_text_color(s_head_left, lv_color_hex(COLOR_DIM), 0);
    lv_obj_set_style_text_color(s_head_right, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_set_style_bg_color(s_seek, lv_color_hex(COLOR_ROW_BG), 0);
    lv_obj_set_style_bg_color(s_thumb, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_set_style_text_color(s_empty, lv_color_hex(COLOR_DIM_HINT), 0);
    lv_obj_set_style_bg_color(s_confirm, lv_color_hex(COLOR_BAR_BG), 0);
    lv_obj_set_style_text_color(lv_obj_get_child(s_confirm, 0), lv_color_hex(COLOR_ACCENT), 0);
    s_queue_mode = queue;
    s_origin = origin;
    s_select_mode = false;
    clear_selection();
    s_filter = FOLDER_NONE;

    /* 每次进来都按当前曲库重建：虚拟列表只建 9 个行槽，几毫秒的事 */
    rebuild_list();

    lv_screen_load(s_scr);
    s_visible = true;

    lvgl_port_set_swipe_cb(list_swipe_cb);
    glyph_prewarm_start();
}

void list_ui_show(const void *cover_src)
{
    (void)cover_src; /* 纯黑底，不铺封面 */
    show_common(false, LIST_ORIGIN_PLAYER);
}

void list_ui_show_from(const void *cover_src, list_origin_t origin)
{
    (void)cover_src;
    show_common(false, origin);
}

void list_ui_show_queue(void)
{
    show_common(true, LIST_ORIGIN_PLAYER);
}

void list_ui_show_queue_from(list_origin_t origin)
{
    show_common(true, origin);
}

void list_ui_hide(void)
{
    if (!s_visible) {
        return;
    }
    teardown();
    player_ui_resume();
}

void list_ui_prebuild(void)
{
    /* 曲名文字是要在绘制那一帧才栅格化的，提前把字形热进缓存，
     * 左滑进列表时就不会因为现渲染而卡一拍。 */
    glyph_prewarm_start();
}

static void prebuild_once_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    list_ui_prebuild();
}

void list_ui_prebuild_soon(void)
{
    lv_timer_t *t = lv_timer_create(prebuild_once_cb, 700, NULL);
    if (t != NULL) {
        lv_timer_set_repeat_count(t, 1);
    }
}

void list_ui_invalidate(void)
{
    if (!s_visible && s_vlist) {
        lv_obj_delete(s_vlist);
        s_vlist = NULL;
    }
    glyph_prewarm_cancel();
    ESP_LOGI(TAG, "曲库变了：字形预热作废");
}

/* 下面两个是历史诊断入口：虚拟列表方案下没有意义，保留空实现避免外部引用报错 */
void list_ui_bench(void)
{
}

void list_ui_test_page(void)
{
}
