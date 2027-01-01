#include "ui/music_palette.h"
#include "ui/quick_panel.h"
#include "ui/bt_ui.h"

#include <string.h>
#include "core/hardware/board_clock.h"
#include "core/hardware/display.h"
#include "core/hardware/keys.h"
#include "core/music/volume_control.h"
#include "core/ui/font_ttf.h"
#include "core/ui/lvgl_port.h"
#include "ui/list_ui.h"
#include "ui/menu_ui.h"
#include "ui/online_ui.h"
#include "ui/player_ui.h"
#include "ui/press_feedback.h"
#include "ui/reader_ui.h"
#include "ui/settings_ui.h"
#include "ui/wifi_ui.h"

#define SURFACE UI_THEME(0x26282F, MUSIC_SURFACE)
#define WHITE UI_THEME(0xFAFBFF, MUSIC_WHITE)
#define MUTED UI_THEME(0xBCC0CC, MUSIC_MUTED)

typedef struct {
    lv_obj_t *slider;
    lv_obj_t *percent;
    lv_obj_t *icon;
} level_bar_t;

static lv_obj_t *s_root, *s_time, *s_date, *s_battery;
static lv_obj_t *s_title, *s_artist, *s_play, *s_art, *s_note;
static lv_timer_t *s_timer;
static level_bar_t s_light, s_volume;
static bool s_dirty, s_closing;
static uint32_t s_last_battery;

static lv_obj_t *box(lv_obj_t *parent, int width, int height, int left, int top, int radius, uint32_t color)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_scrollable(obj, false);
    lv_obj_set_size(obj, width, height);
    lv_obj_set_pos(obj, left, top);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    return obj;
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_style_text_font(obj, font ? font : &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_label_set_text(obj, text);
    return obj;
}

static void refresh(lv_timer_t *timer)
{
    time_t wall;
    struct tm date;
    if (board_clock_read(&wall) == ESP_OK && gmtime_r(&wall, &date)) {
        static const char *days[] = {"日", "一", "二", "三", "四", "五", "六"};
        lv_label_set_text_fmt(s_time, "%02d:%02d", date.tm_hour, date.tm_min);
        if (font_ttf_get()) {
            lv_label_set_text_fmt(s_date, "%d月%d日 周%s", date.tm_mon + 1, date.tm_mday, days[date.tm_wday]);
        } else {
            lv_label_set_text_fmt(s_date, "%02d/%02d", date.tm_mon + 1, date.tm_mday);
        }
    } else {
        lv_label_set_text(s_time, "--:--");
        lv_label_set_text(s_date, "--/--");
    }
    if (!timer || lv_tick_elaps(s_last_battery) >= 15000) {
        s_last_battery = lv_tick_get();
        int level = keys_battery_percent();
        const char *icon = level >= 90 ? LV_SYMBOL_BATTERY_FULL : level >= 65 ? LV_SYMBOL_BATTERY_3 :
                           level >= 40 ? LV_SYMBOL_BATTERY_2 : level >= 15 ? LV_SYMBOL_BATTERY_1 : LV_SYMBOL_BATTERY_EMPTY;
        if (level < 0) lv_label_set_text(s_battery, "--% " LV_SYMBOL_BATTERY_EMPTY);
        else lv_label_set_text_fmt(s_battery, "%d%% %s", level, icon);
    }
}

void quick_panel_cover(const void *cover)
{
    if (!s_root) return;
    lv_obj_set_hidden(s_note, cover != NULL);
    lv_obj_set_hidden(s_art, !cover);
    if (cover) {
        lv_img_set_src(s_art, cover);
        lv_img_set_zoom(s_art, 53);
        lv_obj_center(s_art);
        lv_obj_invalidate(s_art);
    }
}

void quick_panel_track(const char *title, const char *artist, const void *cover, bool playing)
{
    if (!s_root) return;
    if (!*title) title = font_ttf_get() ? "未播放" : "Not playing";
    if (strcmp(title, lv_label_get_text(s_title))) lv_label_set_text(s_title, title);
    if (strcmp(artist, lv_label_get_text(s_artist))) lv_label_set_text(s_artist, artist);
    lv_label_set_text(s_play, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    quick_panel_cover(cover);
}

static void update_bar(level_bar_t *bar, int value)
{
    lv_label_set_text_fmt(bar->percent, "%d%%", value);
    lv_obj_set_style_text_color(bar->icon, lv_color_hex(value > 13 ? SURFACE : MUTED), 0);
    if (bar == &s_volume) {
        lv_label_set_text(bar->icon, !value ? LV_SYMBOL_MUTE : value < 50 ? LV_SYMBOL_VOLUME_MID : LV_SYMBOL_VOLUME_MAX);
    }
}

bool quick_panel_update_volume(int level)
{
    if (!s_root) return false;
    if (lv_slider_get_value(s_volume.slider) != level) lv_slider_set_value(s_volume.slider, level, LV_ANIM_OFF);
    update_bar(&s_volume, level);
    s_dirty = true;
    return true;
}

static void level_changed(lv_event_t *event)
{
    level_bar_t *bar = lv_event_get_user_data(event);
    int value = lv_slider_get_value(bar->slider);
    if (bar == &s_volume) {
        volume_control_set_locked(value);
    } else {
        if (display_set_brightness((value * 255 + 50) / 100) != ESP_OK) {
            value = (display_get_brightness() * 100 + 127) / 255;
            lv_slider_set_value(bar->slider, value, LV_ANIM_OFF);
        }
        update_bar(bar, value);
    }
}

static void make_bar(level_bar_t *bar, int left, int value)
{
    lv_obj_t *card = box(s_root, 76, 290, left, 116, UI_THEME(18, 28), SURFACE);
    bar->percent = label(card, "", &lv_font_montserrat_20, WHITE);
    lv_obj_align(bar->percent, LV_ALIGN_TOP_MID, 0, 14);
    bar->slider = lv_slider_create(card);
    lv_obj_remove_style_all(bar->slider);
    lv_obj_set_size(bar->slider, 76, 242);
    lv_obj_align(bar->slider, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(bar->slider, lv_color_hex(UI_THEME(WHITE, MUSIC_PRIMARY)), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar->slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(bar->slider, 16, LV_PART_INDICATOR);
    lv_slider_set_range(bar->slider, bar == &s_light ? 1 : 0, 100);
    lv_slider_set_value(bar->slider, value, LV_ANIM_OFF);
    bar->icon = label(bar->slider, LV_SYMBOL_EYE_OPEN, &lv_font_montserrat_24, MUTED);
    lv_obj_align(bar->icon, LV_ALIGN_BOTTOM_MID, 0, -16);
    update_bar(bar, value);
    lv_obj_add_event_cb(bar->slider, level_changed, LV_EVENT_VALUE_CHANGED, bar);
}

static void action_clicked(lv_event_t *event)
{
    if (!s_closing && !lvgl_port_touch_moved()) {
        player_ui_dispatch_action((player_ui_action_t)(intptr_t)lv_event_get_user_data(event));
    }
}

static void make_player(void)
{
    lv_obj_t *card = box(s_root, 244, 290, 20, 116, UI_THEME(20, 32), SURFACE);
    lv_obj_t *thumb = box(card, 94, 94, 16, 16, UI_THEME(12, 22), UI_THEME(0x41434B, MUSIC_HIGH));
    lv_obj_set_style_clip_corner(thumb, true, 0);
    s_note = label(thumb, LV_SYMBOL_AUDIO, &lv_font_montserrat_40, WHITE);
    lv_obj_center(s_note);
    s_art = lv_img_create(thumb);
    s_title = label(card, "", font_ttf_get_heading(), WHITE);
    s_artist = label(card, "", font_ttf_get(), MUTED);
    lv_obj_set_pos(s_title, 16, 118);
    lv_obj_set_pos(s_artist, 16, 157);
    lv_obj_set_width(s_title, 212);
    lv_obj_set_width(s_artist, 212);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_long_mode(s_artist, LV_LABEL_LONG_SCROLL_CIRCULAR);
    static const player_ui_action_t actions[] = {PLAYER_UI_ACT_PREV, PLAYER_UI_ACT_PLAY_PAUSE, PLAYER_UI_ACT_NEXT};
    for (int index = 0; index < 3; ++index) {
        bool center = index == 1;
        lv_obj_t *button = box(card, 66, 66, 13 + 76 * index, 204, 33, center ? UI_THEME(0x99E4D5, MUSIC_PRIMARY) : UI_THEME(SURFACE, MUSIC_HIGH));
        lv_obj_t *symbol = label(button, index == 0 ? LV_SYMBOL_PREV : LV_SYMBOL_NEXT, &lv_font_montserrat_26,
                                 center ? UI_THEME(SURFACE, MUSIC_INK) : WHITE);
        lv_obj_center(symbol);
        if (center) s_play = symbol;
        press_feedback_attach(button);
        lv_obj_add_event_cb(button, action_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)actions[index]);
    }
    player_ui_refresh_quick_panel();
}

static void dismiss(void)
{
    lv_timer_delete(s_timer);
    lv_obj_delete(s_root);
    s_root = NULL;
    if (s_dirty) volume_control_save();
    s_dirty = false;
    s_closing = false;
    lvgl_port_reset_gesture();
}

static void slide_finished(lv_anim_t *animation)
{
    dismiss();
}

static void move_panel(void *obj, int32_t offset)
{
    lv_obj_set_y(obj, offset);
}

static void slide(bool closing)
{
    if (s_closing) return;
    s_closing = closing;
    lv_anim_t animation;
    lv_anim_init(&animation);
    lv_anim_set_var(&animation, s_root);
    lv_anim_set_exec_cb(&animation, move_panel);
    lv_anim_set_values(&animation, closing ? lv_obj_get_y(s_root) : -460, closing ? -460 : 0);
    lv_anim_set_time(&animation, 170);
    lv_anim_set_path_cb(&animation, lv_anim_path_ease_out);
    if (closing) lv_anim_set_ready_cb(&animation, slide_finished);
    lv_anim_start(&animation);
}

static void handle_clicked(lv_event_t *event)
{
    if (!lvgl_port_touch_moved()) slide(true);
}

static void settings_clicked(lv_event_t *event)
{
    if (s_closing || lvgl_port_touch_moved()) return;
    dismiss();
    settings_ui_show_quick();
}

static void show(void)
{
    s_root = box(lv_layer_top(), 460, 460, 0, 0, 0, MUSIC_BG);
    s_time = label(s_root, "", &lv_font_montserrat_40, WHITE);
    lv_obj_set_pos(s_time, 25, 15);
    s_date = label(s_root, "", font_ttf_get(), WHITE);
    lv_obj_set_pos(s_date, 26, 68);
    s_battery = label(s_root, "", &lv_font_montserrat_20, WHITE);
    lv_obj_align(s_battery, LV_ALIGN_TOP_RIGHT, -83, 26);
    lv_obj_t *gear = label(s_root, LV_SYMBOL_SETTINGS, &lv_font_montserrat_32, WHITE);
    lv_obj_align(gear, LV_ALIGN_TOP_RIGHT, -26, 19);
    lv_obj_set_clickable(gear, true);
    lv_obj_set_ext_click_area(gear, 14);
    press_feedback_attach(gear);
    lv_obj_add_event_cb(gear, settings_clicked, LV_EVENT_CLICKED, NULL);
    make_player();
    make_bar(&s_light, 276, (display_get_brightness() * 100 + 127) / 255);
    make_bar(&s_volume, 364, volume_control_get());
    lv_obj_t *handle = box(s_root, 112, 6, 174, 435, 3, WHITE);
    lv_obj_set_ext_click_area(handle, 18);
    lv_obj_add_event_cb(handle, handle_clicked, LV_EVENT_CLICKED, NULL);
    refresh(NULL);
    s_timer = lv_timer_create(refresh, 1000, NULL);
    slide(false);
}

bool quick_panel_visible(void)
{
    return s_root != NULL;
}

bool quick_panel_swipe(lv_dir_t direction)
{
    if (s_root) {
        if (direction == LV_DIR_TOP) slide(true);
        return true;
    }
    if (direction != LV_DIR_BOTTOM || menu_ui_is_visible() || list_ui_is_visible() ||
        online_ui_list_visible() || wifi_ui_list_visible() || reader_ui_blocks_panel() || bt_ui_visible()) {
        return false;
    }
    show();
    return true;
}
