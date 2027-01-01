/* 左滑大列表菜单：一列三个大卡片（播放列表 / 本地音乐 / 音乐扫描）
 *
 * 与 3×3 网格菜单（ui/menu_ui.c）并存，两者共用同一套视觉与手势：
 * 纯黑底、深灰圆角卡片、青色强调色；下滑或右滑回播放页。
 *
 * "音乐扫描"直接进扫描页（scan_ui），退出时回本页——扫描不再挂在
 * "设置 → 本地音乐"下面，两个菜单各留一条最短路径。
 */
#include "ui/menu_list_ui.h"

#include <string.h>

#include "core/ui/lvgl_port.h"
#include "core/ui/font_ttf.h"
#include "esp_log.h"
#include "lvgl.h"
#include "ui/font_menu_30.h"
#include "ui/list_ui.h"
#include "ui/lyrics_ui.h"
#include "ui/menu_ui.h"
#include "ui/online_ui.h"
#include "ui/player_ui.h"
#include "ui/scan_ui.h"
#include "ui/settings_ui.h"

static const char *TAG = "menu_list";

/* ---- 布局：一列三个大卡片，宽 412，高 96，间隔 18 ---- */
#define SCR_W        460
#define SCR_H        460
#define HEAD_H       72                       /* 顶部标题栏高度 */
#define ROW_W        412
#define ROW_H        96
#define ROW_GAP      18
#define ROW_RADIUS   UI_THEME(20, 24)
#define LIST_Y       (HEAD_H + 8)             /* = 80，三行铺到 404 */

/* ---- 配色（与网格菜单、列表页一致） ---- */
#include "ui/music_palette.h"
#define COLOR_BG       MUSIC_BG
#define COLOR_ROW_ON   MUSIC_SURFACE
#define COLOR_TEXT     MUSIC_WHITE
#define COLOR_DIM      MUSIC_MUTED
#define COLOR_ACCENT   MUSIC_PRIMARY

static lv_obj_t *s_scr;
static bool s_visible;

/** 进列表页：先拆掉自己的屏幕再开目标页，避免中间闪一下播放页 */
static void enter_list(bool queue_mode)
{
    lvgl_port_set_swipe_cb(NULL);
    if (s_scr != NULL) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    s_visible = false;
    if (queue_mode) {
        list_ui_show_queue_from(LIST_ORIGIN_LIST_MENU);
    } else {
        list_ui_show_from(NULL, LIST_ORIGIN_LIST_MENU);
    }
}

static void queue_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return; /* 是滑动不是点击 */
    }
    ESP_LOGI(TAG, "点击：播放列表");
    enter_list(true);
}

static void local_music_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    ESP_LOGI(TAG, "点击：本地音乐");
    enter_list(false);
}

/** 音乐扫描：直接进扫描页；from_list = true，退出时回本页而不是回设置 */
static void music_scan_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    ESP_LOGI(TAG, "点击：音乐扫描");
    lvgl_port_set_swipe_cb(NULL);
    if (s_scr != NULL) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    s_visible = false;
    scan_ui_show_from(true);
}

/** 手势：下滑或左滑都回播放页 */
static void menu_swipe_cb(lv_dir_t dir)
{
    if (dir == LV_DIR_BOTTOM || dir == LV_DIR_LEFT) {
        menu_list_ui_hide();
    }
}

/** 建一行大卡片：左图标、中间文字、右箭头 */
static lv_obj_t *make_item(int index, const char *symbol, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *row = lv_obj_create(s_scr);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, ROW_W, ROW_H);
    lv_obj_align(row, LV_ALIGN_TOP_MID, 0, LIST_Y + index * (ROW_H + ROW_GAP));
    lv_obj_set_style_bg_color(row, lv_color_hex(COLOR_ROW_ON), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, ROW_RADIUS, 0);
    if (!music_theme_md3()) {
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(MUSIC_LINE), 0);
        lv_obj_set_style_border_opa(row, LV_OPA_COVER, 0);
    }
    lv_obj_set_style_bg_color(row, lv_color_hex(MUSIC_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_scrollable(row, false);
    lv_obj_set_clickable(row, true);

    lv_obj_t *icon = lv_label_create(row);
    lv_label_set_text(icon, symbol);
    lv_obj_set_style_text_font(icon, &lv_font_montserrat_32, 0); /* 内置符号字体 */
    const uint32_t tint = index == 0 ? MUSIC_SECONDARY : index == 1 ? MUSIC_PRIMARY : MUSIC_TERTIARY;
    lv_obj_set_style_text_color(icon, lv_color_hex(tint), 0);
    lv_obj_set_size(icon, 60, 60);
    lv_obj_set_style_radius(icon, 18, 0);
    lv_obj_set_style_bg_color(icon, lv_color_hex(tint), 0);
    lv_obj_set_style_bg_opa(icon, LV_OPA_10, 0);
    lv_obj_set_style_text_align(icon, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_top(icon, (60 - lv_font_get_line_height(&lv_font_montserrat_32)) / 2, 0);
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, 16, 0);

    lv_obj_t *label = lv_label_create(row);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font_ttf_get_heading() ? font_ttf_get_heading() : &font_menu_30, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 92, 0);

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

void menu_list_ui_show(void)
{
    if (s_visible) {
        return;
    }
    /* 别的页面开着就别压上来（理由同网格菜单：整屏盖住 + 手势被换成只认下滑） */
    if (list_ui_is_visible() || lyrics_ui_is_visible() || online_ui_is_visible() ||
        settings_ui_is_visible() || menu_ui_is_visible()) {
        ESP_LOGW(TAG, "已有页面在前台，忽略本次打开大列表菜单");
        return;
    }

    s_scr = lv_obj_create(NULL); /* 独立屏幕 */
    lv_obj_remove_style_all(s_scr);
    lv_obj_set_size(s_scr, SCR_W, SCR_H);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr, false);
    lv_obj_set_clickable(s_scr, true);

    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(menu_swipe_cb);

    lv_obj_t *title = lv_label_create(s_scr);
    lv_label_set_text(title, "菜单");
    lv_obj_set_style_text_font(title, font_ttf_get_heading() ? font_ttf_get_heading() : &font_menu_30, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 18);

    make_item(0, LV_SYMBOL_LIST, "播放列表", queue_cb);
    make_item(1, LV_SYMBOL_AUDIO, "本地音乐", local_music_cb);
    make_item(2, LV_SYMBOL_REFRESH, "音乐扫描", music_scan_cb);

    lv_screen_load(s_scr);
    s_visible = true;
    ESP_LOGI(TAG, "大列表菜单已打开");
}

void menu_list_ui_hide(void)
{
    if (!s_visible) {
        return;
    }
    s_visible = false;
    lvgl_port_set_swipe_cb(NULL);
    player_ui_resume(); /* 先切回播放页，再删自己的屏幕 */
    if (s_scr != NULL) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    ESP_LOGI(TAG, "大列表菜单已关闭");
}

bool menu_list_ui_is_visible(void)
{
    return s_visible;
}
