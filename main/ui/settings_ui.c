/**
 * @file settings_ui.c
 * @brief 播放设置页：音量 / 界面 / 时间调节 / Wi-Fi 设置
 *
 * 由 3×3 网格菜单的「设置」进入。原来挂在这里的「本地音乐（扫描）」搬去了
 * 左滑大列表菜单的「音乐扫描」，「文件传输」搬到网格菜单的「文件传输」格，
 *
 * 视觉与两个菜单一致：纯黑底、深灰圆角卡片、青色强调色。
 * 手势：下滑或右滑返回上一级菜单；左上角箭头同样返回。
 */
#include "ui/settings_ui.h"

#include <stdio.h>
#include <string.h>

#include "core/music/music_player.h"
#include "core/ui/lvgl_port.h"
#include "esp_log.h"
#include "lvgl.h"
#include "ui/font_menu_30.h"
#include "ui/menu_list_ui.h"
#include "ui/menu_ui.h"
#include "ui/player_ui.h"
#include "ui/settings_display_ui.h"
#include "ui/clock_ui.h"
#include "ui/wifi_ui.h"
#include "core/ui/font_ttf.h"
#include "ui/settings_volume_ui.h"

static const char *TAG = "settings_ui";

/* ---- 布局 ---- */
#define SCR_W        460
#define SCR_H        460
#define HEAD_H       72                        /* 顶部标题栏高度 */
#define ROW_W        412
#define ROW_H        76
#define ROW_GAP      12
#define ROW_RADIUS   18
#define LIST_Y       88

/* ---- 配色（与菜单一致） ---- */
#define COLOR_BG      0x000000
#define COLOR_ROW_ON  0x263041
#define COLOR_TEXT    0xF2F6FA
#define COLOR_DIM     0x6C7686
#define COLOR_ACCENT  0x4CC2FF

static lv_obj_t *s_scr;
static bool s_visible;
static lv_obj_t *s_origin;
static lvgl_port_swipe_cb_t s_origin_swipe;
static bool s_from_list;           /* 退出时回大列表菜单（true）还是网格菜单（false） */

/** 进"音量"独立页：先撤自己再开新页，避免中间闪一下播放页 */
static void volume_settings_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    lvgl_port_set_swipe_cb(NULL);
    lvgl_port_reset_gesture();
    lv_obj_delete(s_scr);
    s_scr = NULL;
    s_visible = false;
    settings_volume_ui_show(s_from_list);
}

/** 进"界面"独立页：同上 */
static void ui_settings_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    lvgl_port_set_swipe_cb(NULL);
    lvgl_port_reset_gesture();
    lv_obj_delete(s_scr);
    s_scr = NULL;
    s_visible = false;
    settings_display_ui_show(s_from_list);
}

/** 手势：下滑或右滑都回上一级菜单 */
static void page_swipe_cb(lv_dir_t dir)
{
    if (dir == LV_DIR_BOTTOM || dir == LV_DIR_RIGHT) {
        settings_ui_hide();
    }
}

static void settings_wifi_closed(void)
{
    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(page_swipe_cb);
}

static void wifi_clicked(lv_event_t *event)
{
    if (lvgl_port_touch_moved()) return;
    lvgl_port_set_swipe_cb(NULL);
    lvgl_port_reset_gesture();
    wifi_ui_show(s_scr, settings_wifi_closed);
}

static void time_clicked(lv_event_t *event)
{
    if (!lvgl_port_touch_moved()) {
        clock_ui_show(CLOCK_MANUAL, page_swipe_cb);
    }
}

static void back_clicked_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    settings_ui_hide();
}

/** 建一个操作行：左侧文字、右侧箭头 */
static lv_obj_t *make_item(int index, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *row = lv_obj_create(s_scr);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, ROW_W, ROW_H);
    lv_obj_align(row, LV_ALIGN_TOP_MID, 0, LIST_Y + index * (ROW_H + ROW_GAP));
    lv_obj_set_style_bg_color(row, lv_color_hex(COLOR_ROW_ON), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, ROW_RADIUS, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, lv_color_hex(0x3A4A63), 0);
    lv_obj_set_style_border_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(row, false);
    lv_obj_set_clickable(row, true);

    lv_obj_t *label = lv_label_create(row);
    lv_label_set_text(label, text);
    const lv_font_t *font = index >= 2 ? font_ttf_get() : &font_menu_30;
    lv_obj_set_style_text_font(label, font ? font : &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 28, 0);

    lv_obj_t *arrow = lv_label_create(row);
    lv_label_set_text(arrow, LV_SYMBOL_RIGHT);
    lv_obj_set_style_text_font(arrow, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(arrow, lv_color_hex(COLOR_DIM), 0);
    lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -24, 0);

    if (cb != NULL) {
        lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, NULL);
    }
    return row;
}

void settings_ui_show_quick(void)
{
    if (s_visible || settings_volume_ui_is_visible() || settings_display_ui_is_visible()) return;
    s_origin = lv_scr_act();
    s_origin_swipe = lvgl_port_get_swipe_cb();
    settings_ui_show_from(false);
}

void settings_ui_show(void)
{
    settings_ui_show_from(false);
}

void settings_ui_show_from(bool from_list)
{
    if (s_visible) {
        return;
    }
    s_from_list = from_list;

    s_scr = lv_obj_create(NULL); /* 独立屏幕：和菜单/列表页同样的做法 */
    lv_obj_remove_style_all(s_scr);
    lv_obj_set_size(s_scr, SCR_W, SCR_H);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr, false);
    lv_obj_set_clickable(s_scr, true);

    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(page_swipe_cb);

    /* 顶部：返回箭头 + 标题 */
    lv_obj_t *back = lv_label_create(s_scr);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 18, 20);
    lv_obj_set_clickable(back, true);
    lv_obj_set_ext_click_area(back, 20);
    lv_obj_add_event_cb(back, back_clicked_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = lv_label_create(s_scr);
    lv_label_set_text(title, "播放设置");
    lv_obj_set_style_text_font(title, &font_menu_30, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 18);

    make_item(0, "音量", volume_settings_cb);
    make_item(1, "界面", ui_settings_cb);
    lv_obj_t *manual = make_item(2, font_ttf_get() ? "时间调节" : "Set time", NULL);
    lv_obj_t *wifi = make_item(3, font_ttf_get() ? "Wi-Fi 设置" : "Wi-Fi settings", NULL);
    lv_obj_add_event_cb(manual, time_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(wifi, wifi_clicked, LV_EVENT_CLICKED, NULL);

    lv_screen_load(s_scr);
    s_visible = true;
    ESP_LOGI(TAG, "播放设置页已打开（音量 / 界面 / 时间 / Wi-Fi）");
}

void settings_ui_hide(void)
{
    if (!s_visible) {
        return;
    }
    s_visible = false;
    lvgl_port_set_swipe_cb(NULL);
    lvgl_port_reset_gesture();
    if (s_scr != NULL) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    /* 回上一级菜单：从大列表进来的回大列表，否则回网格 */
    if (s_origin) {
        if (lv_obj_is_valid(s_origin)) {
            lv_screen_load(s_origin);
            lvgl_port_set_swipe_cb(s_origin_swipe);
        } else {
            player_ui_resume();
        }
        s_origin = NULL;
    } else if (s_from_list) {
        menu_list_ui_show();
    } else {
        menu_ui_show();
    }
    ESP_LOGI(TAG, "播放设置页已关闭");
}

bool settings_ui_is_visible(void)
{
    return s_visible;
}

bool settings_ui_was_from_list(void)
{
    return s_from_list;
}
