/**
 * @file settings_ui.c
 * @brief 播放设置页：音量 / 界面 / 时间调节 / Wi-Fi 设置
 *
 * 由 3×3 网格菜单的「设置」进入。原来挂在这里的「本地音乐（扫描）」搬去了
 * 左滑大列表菜单的「音乐扫描」。
 *
 * 视觉与两个菜单一致：纯黑底、深灰圆角卡片、青色强调色。
 * 手势：下滑或右滑返回上一级菜单；左上角箭头同样返回。
 */
#include "ui/music_palette.h"
#include "ui/settings_ui.h"
#include "ui/bt_ui.h"
#include "ui/net_panel.h"
#include "core/hardware/usb_audio.h"
#include "core/network/wireless_mode.h"
#include "app_settings.h"
#include "core/network/bt_music.h"
#include "core/network/wifi_mgr.h"
#include "esp_system.h"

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
#define ROW_W        424
#define ROW_H        UI_THEME(66, 70)
#define ROW_GAP      UI_THEME(10, 6)
#define ROW_RADIUS   22
#define LIST_Y       78

/* ---- 配色（与菜单一致） ---- */
#define COLOR_BG      MUSIC_BG
#define COLOR_ROW_ON  UI_THEME(0x263041, MUSIC_SURFACE)
#define COLOR_TEXT    UI_THEME(0xF2F6FA, MUSIC_WHITE)
#define COLOR_DIM     UI_THEME(0x6C7686, MUSIC_DIM)
#define COLOR_ACCENT  UI_THEME(0x4CC2FF, MUSIC_PRIMARY)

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

static lv_obj_t *s_wireless, *s_modes, *s_confirm;
static lv_obj_t *s_radio_hint;
static wireless_mode_t s_pending;

static const char *mode_name(wireless_mode_t mode)
{
    if (mode == RADIO_RF) return font_ttf_get() ? "射频模式" : "RF mode";
    return font_ttf_get() ? "飞行模式" : "Flight";
}

static void wireless_back(void)
{
    lv_obj_t **top = s_confirm ? &s_confirm : s_modes ? &s_modes : &s_wireless;
    if (!*top) return;
    lv_obj_delete(*top);
    *top = NULL;
    lvgl_port_reset_gesture();
    if (!s_wireless) lvgl_port_set_swipe_cb(page_swipe_cb);
}

static void wireless_swipe(lv_dir_t dir)
{
    if (dir == LV_DIR_RIGHT || dir == LV_DIR_BOTTOM) wireless_back();
}

static void wireless_back_clicked(lv_event_t *event)
{
    if (!lvgl_port_touch_moved()) wireless_back();
}

static lv_obj_t *wireless_panel(lv_obj_t *parent, const char *title)
{
    lv_obj_t *panel = net_panel(parent);
    if (!font_ttf_get()) lv_obj_set_style_text_font(panel, &lv_font_montserrat_24, 0);
    net_btn(panel, 20, 14, 100, font_ttf_get() ? "返回" : "Back", wireless_back_clicked, NULL);
    lv_obj_t *label = lv_label_create(panel);
    lv_label_set_text(label, title);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, 25);
    return panel;
}

static void restart_clicked(lv_event_t *event)
{
    if (lvgl_port_touch_moved()) return;
    if (app_settings_save_locked() == ESP_OK && wireless_mode_save(s_pending) == ESP_OK) esp_restart();
    lv_label_set_text(lv_event_get_user_data(event), font_ttf_get() ? "保存失败，请重试" : "Save failed. Retry.");
}

static void mode_clicked(lv_event_t *event)
{
    if (lvgl_port_touch_moved() || s_confirm) return;
    s_pending = (wireless_mode_t)(uintptr_t)lv_event_get_user_data(event);
    if (s_pending == wireless_mode_get()) return;
    s_confirm = wireless_panel(s_modes, font_ttf_get() ? "切换模式" : "Switch mode");
    lv_obj_t *label = lv_label_create(s_confirm);
    lv_label_set_text_fmt(label, font_ttf_get() ? "切换至%s？\n播放将停止，设备将重启。" : "%s?\nPlayback stops on restart.", mode_name(s_pending));
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(label, LV_ALIGN_CENTER, 0, -30);
    net_btn(s_confirm, 36, 310, 180, font_ttf_get() ? "取消" : "Cancel", wireless_back_clicked, NULL);
    net_btn(s_confirm, 244, 310, 180, font_ttf_get() ? "确认重启" : "Restart", restart_clicked, label);
}

static void modes_clicked(lv_event_t *event)
{
    if (lvgl_port_touch_moved() || s_modes) return;
    s_modes = wireless_panel(s_wireless, font_ttf_get() ? "模式选择" : "Mode");
    for (unsigned mode = RADIO_FLIGHT; mode <= RADIO_RF; ++mode) {
        lv_obj_t *button = net_btn(s_modes, 18, 110 + mode * 136, ROW_W, mode_name(mode), mode_clicked, (void *)(uintptr_t)mode);
        lv_obj_set_height(button, ROW_H);
        lv_obj_t *hint = lv_label_create(s_modes);
        lv_label_set_text(hint, mode == RADIO_RF ? (font_ttf_get() ? "可独立开关 Wi-Fi 和蓝牙" : "Separate Wi-Fi and Bluetooth switches") :
                                                  (font_ttf_get() ? "关闭 Wi-Fi 和蓝牙" : "Wi-Fi and Bluetooth off"));
        lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 200 + mode * 136);
        if (mode == wireless_mode_get()) {
            lv_obj_set_style_bg_color(button, lv_color_hex(MUSIC_PRIMARY), 0);
            lv_obj_set_style_text_color(button, lv_color_hex(MUSIC_BG), 0);
            lv_obj_clear_flag(button, LV_OBJ_FLAG_CLICKABLE);
        }
    }
}

static void settings_wifi_closed(void)
{
    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(wireless_swipe);
}

static void radio_clicked(lv_event_t *event)
{
    if (lvgl_port_touch_moved()) return;
    wireless_radio_t radio = (wireless_radio_t)(uintptr_t)lv_event_get_user_data(event);
    if (!wireless_enabled()) {
        modes_clicked(event);
        return;
    }
    if (!wireless_radio_enabled(radio)) {
        lv_label_set_text(s_radio_hint, font_ttf_get() ? "请先打开右侧开关" : "Turn on the switch first");
        return;
    }
    if (radio == WIRELESS_BT) {
        bt_ui_open(event);
        return;
    }
    lvgl_port_set_swipe_cb(NULL);
    lvgl_port_reset_gesture();
    wifi_ui_show(s_wireless, settings_wifi_closed);
}

static void row_icon(lv_obj_t *row, const char *symbol)
{
    lv_obj_t *icon = lv_obj_create(row);
    lv_obj_remove_style_all(icon);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(icon, 48, 48);
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, 18, 0);
    lv_obj_set_style_text_color(icon, lv_color_hex(COLOR_ACCENT), 0);
    if (symbol) {
        lv_obj_t *glyph = lv_label_create(icon);
        lv_obj_set_style_text_font(glyph, &lv_font_montserrat_32, 0);
        lv_label_set_text(glyph, symbol);
        lv_obj_center(glyph);
        return;
    }
    lv_obj_set_size(icon, 32, 32);
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, 26, 0);
    lv_obj_set_style_radius(icon, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(icon, 3, 0);
    lv_obj_set_style_border_color(icon, lv_color_hex(COLOR_ACCENT), 0);
    static const lv_point_t hands[] = {{0, 0}, {0, 9}, {7, 13}};
    lv_obj_t *line = lv_line_create(icon);
    lv_line_set_points(line, hands, 3);
    lv_obj_set_pos(line, 13, 4);
    lv_obj_set_style_line_width(line, 3, 0);
    lv_obj_set_style_line_rounded(line, true, 0);
    lv_obj_set_style_line_color(line, lv_color_hex(COLOR_ACCENT), 0);
}

static void radio_changed(lv_event_t *event)
{
    lv_obj_t *toggle = lv_event_get_target(event);
    wireless_radio_t radio = (wireless_radio_t)(uintptr_t)lv_event_get_user_data(event);
    bool enabled = lv_obj_has_state(toggle, LV_STATE_CHECKED);
    bool ok = radio == WIRELESS_WIFI ? wifi_mgr_set_enabled(enabled) == ESP_OK : bt_music_set_enabled(enabled);
    if (!ok) {
        if (wireless_radio_enabled(radio)) lv_obj_add_state(toggle, LV_STATE_CHECKED);
        else lv_obj_clear_state(toggle, LV_STATE_CHECKED);
        if (radio == WIRELESS_BT && bt_music_shutting_down())
            lv_label_set_text(s_radio_hint, font_ttf_get() ? "蓝牙正在关闭，请稍候" : "Bluetooth is shutting down");
        else lv_label_set_text(s_radio_hint, font_ttf_get() ? "切换失败，请重试" : "Switch failed. Retry.");
        return;
    }
    lv_label_set_text(s_radio_hint, "");
}

static void wireless_item(int index, const char *symbol, const char *text, wireless_radio_t radio)
{
    void *data = (void *)(uintptr_t)radio;
    lv_obj_t *button = net_btn(s_wireless, 18, 100 + index * 104, ROW_W, text,
                               radio ? radio_clicked : modes_clicked, data);
    lv_obj_set_height(button, ROW_H);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_radius(button, ROW_RADIUS, 0);
    lv_obj_t *label = lv_obj_get_child(button, 0);
    lv_obj_set_width(label, ROW_W - (radio ? 184 : 96));
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 82, 0);
    row_icon(button, symbol);
    if (!radio) return;
    lv_obj_t *toggle = lv_switch_create(button);
    lv_obj_set_size(toggle, 68, 36);
    lv_obj_align(toggle, LV_ALIGN_RIGHT_MID, -22, 0);
    lv_obj_set_ext_click_area(toggle, 12);
    lv_obj_clear_flag(toggle, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_style_bg_color(toggle, lv_color_hex(UI_THEME(0x485568, MUSIC_LINE)), LV_PART_MAIN);
    lv_obj_set_style_bg_color(toggle, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
    if (wireless_radio_enabled(radio)) lv_obj_add_state(toggle, LV_STATE_CHECKED);
    if (!wireless_enabled()) lv_obj_add_state(toggle, LV_STATE_DISABLED);
    lv_obj_add_event_cb(toggle, radio_changed, LV_EVENT_VALUE_CHANGED, data);
}

static void wireless_clicked(lv_event_t *event)
{
    if (lvgl_port_touch_moved() || s_wireless) return;
    bool chinese = font_ttf_get() != NULL;
    s_wireless = wireless_panel(s_scr, chinese ? "无线通信" : "Wireless");
    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(wireless_swipe);
    char text[80];
    snprintf(text, sizeof(text), chinese ? "模式选择：%s" : "Mode: %s", mode_name(wireless_mode_get()));
    wireless_item(0, LV_SYMBOL_SETTINGS, text, 0);
    wireless_item(1, LV_SYMBOL_WIFI, chinese ? "Wi-Fi 设置" : "Wi-Fi settings", WIRELESS_WIFI);
    wireless_item(2, LV_SYMBOL_BLUETOOTH, chinese ? "蓝牙音频" : "Bluetooth audio", WIRELESS_BT);
    s_radio_hint = lv_label_create(s_wireless);
    lv_label_set_text(s_radio_hint, wireless_enabled() ? "" : (chinese ? "飞行模式下不可开启" : "Disabled in flight mode"));
    lv_obj_align(s_radio_hint, LV_ALIGN_BOTTOM_MID, 0, -20);
}

static void time_clicked(lv_event_t *event)
{
    if (!lvgl_port_touch_moved()) {
        clock_ui_show(CLOCK_MANUAL, page_swipe_cb);
    }
}

static lv_obj_t *rate_label, *rate_hint;

static void show_rate(void)
{
    uint32_t hz = usb_audio_rate();
    lv_label_set_text_fmt(rate_label, font_ttf_get() ? "UAC 采样率   %s kHz" : "UAC   %s kHz",
                          hz == 88200 ? "88.2" : hz == 96000 ? "96" : "48");
}

static void choose_rate(lv_event_t *event)
{
    if (lvgl_port_touch_moved()) return;
    uint32_t hz = (uintptr_t)lv_event_get_user_data(event);
    if (usb_audio_save_rate(hz) != ESP_OK) {
        lv_label_set_text(rate_hint, font_ttf_get() ? "保存失败，请重试" : "Save failed");
        return;
    }
    show_rate();
    wireless_back();
}

static void rate_clicked(lv_event_t *event)
{
    if (lvgl_port_touch_moved() || s_wireless) return;
    s_wireless = wireless_panel(s_scr, "UAC   /   24 bit");
    lvgl_port_set_swipe_cb(wireless_swipe);
    const uint32_t rates[] = {48000, 88200, 96000};
    const char *names[] = {"48 kHz", "88.2 kHz", "96 kHz"};
    for (int i = 0; i < 3; ++i) {
        lv_obj_t *btn = net_btn(s_wireless, 18, 100 + i * 88, ROW_W, names[i],
                                choose_rate, (void *)(uintptr_t)rates[i]);
        lv_obj_set_height(btn, 68);
        if (usb_audio_rate() == rates[i]) lv_obj_set_style_bg_color(btn, lv_color_hex(UI_THEME(0x245A68, MUSIC_SELECTED)), 0);
    }
    rate_hint = lv_label_create(s_wireless);
    lv_label_set_text(rate_hint, font_ttf_get() ? "下次进入 UAC 模式时生效" : "Applies on next UAC boot");
    lv_obj_align(rate_hint, LV_ALIGN_BOTTOM_MID, 0, -42);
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
static lv_obj_t *make_item(int index, const char *symbol, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *row = lv_obj_create(s_scr);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, ROW_W, ROW_H);
    lv_obj_align(row, LV_ALIGN_TOP_MID, 0, LIST_Y + index * (ROW_H + ROW_GAP));
    lv_obj_set_style_bg_color(row, lv_color_hex(COLOR_ROW_ON), 0);
    lv_obj_set_style_bg_color(row, lv_color_hex(UI_THEME(0x344A61, MUSIC_PRESSED)), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, ROW_RADIUS, 0);
    if (!music_theme_md3()) {
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(0x3A4A63), 0);
        lv_obj_set_style_border_opa(row, LV_OPA_COVER, 0);
    }
    lv_obj_set_scrollable(row, false);
    lv_obj_set_clickable(row, true);

    row_icon(row, symbol);
    lv_obj_t *label = lv_label_create(row);
    lv_label_set_text(label, text);
    const lv_font_t *font = font_ttf_get_heading();
    if (!font) font = font_ttf_get();
    lv_obj_set_style_text_font(label, font ? font : (index < 2 ? &font_menu_30 : &lv_font_montserrat_24), 0);
    lv_obj_set_style_text_color(label, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 82, 0);

    lv_obj_t *arrow = lv_label_create(row);
    lv_label_set_text(arrow, LV_SYMBOL_RIGHT);
    lv_obj_set_style_text_font(arrow, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(arrow, lv_color_hex(COLOR_DIM), 0);
    lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -24, 0);

    lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, NULL);
    return label;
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
    const lv_font_t *heading = font_ttf_get_heading();
    lv_obj_set_style_text_font(title, heading ? heading : &font_menu_30, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 18);

    make_item(0, LV_SYMBOL_VOLUME_MAX, "音量", volume_settings_cb);
    make_item(1, LV_SYMBOL_IMAGE, "界面", ui_settings_cb);
    make_item(2, NULL, font_ttf_get() ? "时间调节" : "Set time", time_clicked);
    make_item(3, LV_SYMBOL_WIFI, font_ttf_get() ? "无线通信" : "Wireless", wireless_clicked);

    rate_label = make_item(4, LV_SYMBOL_USB, "", rate_clicked);
    show_rate();
    lv_screen_load(s_scr);
    s_visible = true;
    ESP_LOGI(TAG, "播放设置页已打开（音量 / 界面 / 时间 / 无线通信）");
}

void settings_ui_hide(void)
{
    if (!s_visible) {
        return;
    }
    s_visible = false;
    s_wireless = s_modes = s_confirm = NULL;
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
