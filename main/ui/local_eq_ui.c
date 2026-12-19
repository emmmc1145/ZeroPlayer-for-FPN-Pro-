#include "ui/local_eq_ui.h"
#include "ui/clock_ui.h"

#include "core/music/local_eq.h"
#include "core/hardware/keys.h"
#include "core/ui/font_ttf.h"
#include <string.h>
#include "core/ui/lvgl_port.h"
#include "ui/music_palette.h"
#include "ui/player_ui.h"
#include "lvgl.h"

typedef struct {
    const char *name;
    const char *fallback;
    int8_t gain[EQ_BANDS];
} preset_t;

static const preset_t s_presets[] = {
    {"原声", "Flat",  {0, 0, 0, 0, 0}},
    {"流行", "Pop",   {2, 1, 0, 2, 1}},
    {"人声", "Voice", {-2, -1, 2, 3, 0}},
    {"低音", "Bass",  {5, 3, 0, 0, 0}},
    {"摇滚", "Rock",  {4, 1, -2, 2, 3}},
};

#define PRESET_COUNT (sizeof(s_presets) / sizeof(s_presets[0]))

static lv_obj_t *s_buttons[PRESET_COUNT];
static lv_obj_t *s_status;
static lv_timer_t *s_poll;
static uint32_t s_result_at;
static lv_obj_t *s_page;
static lv_obj_t *s_menu;
static lv_obj_t *s_editor;
static lv_obj_t *s_switch;
static lv_obj_t *s_sliders[EQ_BANDS];
static lv_obj_t *s_values[EQ_BANDS];

static lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                       int center_x, int center_y, uint32_t color)
{
    lv_obj_t *item = lv_label_create(parent);
    lv_obj_set_style_text_font(item, font, 0);
    lv_obj_set_style_text_color(item, lv_color_hex(color), 0);
    lv_label_set_text(item, text);
    lv_obj_align(item, LV_ALIGN_CENTER, center_x, center_y);
    return item;
}

static lv_obj_t *panel(lv_obj_t *parent, int width, int height, int center_y, uint32_t color)
{
    lv_obj_t *item = lv_obj_create(parent);
    lv_obj_remove_style_all(item);
    lv_obj_set_size(item, width, height);
    lv_obj_set_scrollable(item, false);
    lv_obj_set_style_bg_color(item, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(item, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(item, 20, 0);
    lv_obj_align(item, LV_ALIGN_CENTER, 0, center_y);
    return item;
}

static const lv_font_t *text_font(void)
{
    const lv_font_t *font = font_ttf_get();
    return font ? font : &lv_font_montserrat_20;
}

static void update_presets(local_eq_settings_t settings)
{
    for (size_t index = 0; index < PRESET_COUNT; ++index) {
        bool selected = memcmp(s_presets[index].gain, settings.gain, sizeof(settings.gain)) == 0;
        lv_obj_set_style_bg_color(s_buttons[index], lv_color_hex(selected ? MUSIC_SELECTED : MUSIC_SURFACE), 0);
        lv_obj_set_style_border_width(s_buttons[index], selected ? 1 : 0, 0);
    }
}

static void poll_save(lv_timer_t *timer)
{
    (void)timer;
    if (keys_take_upper_hold()) {
        bool saved = local_eq_save();
        const char *message = saved ? "EQ 已保存，请松开上键" : "保存失败，请松开上键";
        lv_label_set_text(s_status, font_ttf_get() ? message : (saved ? "Saved - release key" : "Save failed"));
        lv_obj_set_style_text_color(s_status, lv_color_hex(saved ? MUSIC_MINT : 0xff9080), 0);
        s_result_at = lv_tick_get();
    } else if (s_result_at && lv_tick_elaps(s_result_at) >= 2000) {
        lv_label_set_text(s_status, "EQ");
        lv_obj_set_style_text_color(s_status, lv_color_hex(MUSIC_WHITE), 0);
        s_result_at = 0;
    }
}

static void close_menu(void)
{
    player_ui_resume();
    lv_obj_delete(s_page);
    s_page = NULL;
}

static void menu_swipe(lv_dir_t direction)
{
    if (direction == LV_DIR_BOTTOM || direction == LV_DIR_RIGHT) close_menu();
}

static void back_clicked(lv_event_t *event)
{
    (void)event;
    if (lvgl_port_touch_moved()) return;
    if (!s_poll) {
        close_menu();
        return;
    }
    poll_save(s_poll);
    keys_watch_upper_hold(false);
    lv_timer_delete(s_poll);
    s_poll = NULL;
    lv_obj_set_hidden(s_editor, true);
    lv_obj_set_hidden(s_menu, false);
    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(menu_swipe);
}

static void show_editor(lv_event_t *event)
{
    (void)event;
    if (lvgl_port_touch_moved() || s_poll) return;
    s_poll = lv_timer_create(poll_save, 80, NULL);
    if (!s_poll) return;
    lvgl_port_set_swipe_cb(NULL);
    lvgl_port_reset_gesture();
    s_result_at = 0;
    lv_label_set_text(s_status, "EQ");
    lv_obj_set_style_text_color(s_status, lv_color_hex(MUSIC_WHITE), 0);
    lv_obj_set_hidden(s_menu, true);
    lv_obj_set_hidden(s_editor, false);
    keys_watch_upper_hold(true);
}

static void add_back(lv_obj_t *parent)
{
    lv_obj_t *back = label(parent, LV_SYMBOL_LEFT, &lv_font_montserrat_26, -192, -198, MUSIC_WHITE);
    lv_obj_set_clickable(back, true);
    lv_obj_set_ext_click_area(back, 19);
    lv_obj_add_event_cb(back, back_clicked, LV_EVENT_CLICKED, NULL);
}

static void toggle_eq(lv_event_t *event)
{
    (void)event;
    local_eq_settings_t settings = local_eq_get();
    settings.enabled = lv_obj_has_state(s_switch, LV_STATE_CHECKED);
    local_eq_set(settings);
}

static void update_value(int band, int gain)
{
    lv_label_set_text_fmt(s_values[band], "%s%d dB", gain > 0 ? "+" : "", gain);
    lv_obj_set_style_text_color(s_values[band], lv_color_hex(gain ? MUSIC_MINT : MUSIC_MUTED), 0);
}

static void gain_changed(lv_event_t *event)
{
    int band = (int)(intptr_t)lv_event_get_user_data(event);
    local_eq_settings_t settings = local_eq_get();
    settings.gain[band] = lv_slider_get_value(s_sliders[band]);
    settings.enabled = true;
    local_eq_set(settings);
    lv_obj_add_state(s_switch, LV_STATE_CHECKED);
    update_value(band, settings.gain[band]);
    update_presets(settings);
}

static void preset_clicked(lv_event_t *event)
{
    if (lvgl_port_touch_moved()) return;
    size_t index = (size_t)lv_event_get_user_data(event);
    local_eq_settings_t settings = {.enabled = true};
    memcpy(settings.gain, s_presets[index].gain, sizeof(settings.gain));
    local_eq_set(settings);
    lv_obj_add_state(s_switch, LV_STATE_CHECKED);
    for (int band = 0; band < EQ_BANDS; ++band) {
        lv_slider_set_value(s_sliders[band], settings.gain[band], LV_ANIM_OFF);
        update_value(band, settings.gain[band]);
    }
    update_presets(settings);
}

static void build_editor(local_eq_settings_t settings)
{
    static const char *names[EQ_BANDS] = {"80 Hz", "250 Hz", "1 kHz", "4 kHz", "12 kHz"};
    s_editor = panel(s_page, 460, 460, 0, MUSIC_BG);
    lv_obj_set_style_radius(s_editor, 0, 0);
    lv_obj_set_hidden(s_editor, true);
    add_back(s_editor);
    s_status = label(s_editor, "EQ", text_font(), 0, -198, MUSIC_WHITE);

    for (int band = 0; band < EQ_BANDS; ++band) {
        int center_x = (band - 2) * 86;
        label(s_editor, names[band], &lv_font_montserrat_16, center_x, 95, MUSIC_WHITE);
        s_values[band] = label(s_editor, "", &lv_font_montserrat_16, center_x, -145, MUSIC_MINT);
        lv_obj_t *slider = lv_slider_create(s_editor);
        s_sliders[band] = slider;
        lv_obj_set_size(slider, 9, 174);
        lv_obj_align(slider, LV_ALIGN_CENTER, center_x, -25);
        lv_slider_set_range(slider, -EQ_LIMIT_DB, EQ_LIMIT_DB);
        lv_slider_set_mode(slider, LV_SLIDER_MODE_SYMMETRICAL);
        lv_slider_set_value(slider, settings.gain[band], LV_ANIM_OFF);
        lv_obj_set_style_bg_color(slider, lv_color_hex(MUSIC_LINE), LV_PART_MAIN);
        lv_obj_set_style_bg_color(slider, lv_color_hex(MUSIC_MINT), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(slider, lv_color_hex(MUSIC_MINT), LV_PART_KNOB);
        lv_obj_set_style_pad_all(slider, 8, LV_PART_KNOB);
        lv_obj_set_ext_click_area(slider, 19);
        lv_obj_add_event_cb(slider, gain_changed, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)band);
        update_value(band, settings.gain[band]);
    }
    for (size_t index = 0; index < PRESET_COUNT; ++index) {
        const preset_t *preset = &s_presets[index];
        lv_obj_t *button = panel(s_editor, 80, 54, 165, MUSIC_SURFACE);
        s_buttons[index] = button;
        lv_obj_align(button, LV_ALIGN_CENTER, ((int)index - 2) * 86, 165);
        lv_obj_set_style_radius(button, 14, 0);
        lv_obj_set_style_border_color(button, lv_color_hex(MUSIC_MINT), 0);
        lv_obj_set_style_bg_color(button, lv_color_hex(MUSIC_PRESSED), LV_STATE_PRESSED);
        label(button, font_ttf_get() ? preset->name : preset->fallback, text_font(), 0, 0, MUSIC_WHITE);
        lv_obj_add_event_cb(button, preset_clicked, LV_EVENT_CLICKED, (void *)index);
    }
    update_presets(settings);
    s_switch = lv_switch_create(s_editor);
    lv_obj_set_size(s_switch, 62, 34);
    lv_obj_align(s_switch, LV_ALIGN_CENTER, 174, -198);
    lv_obj_set_style_bg_color(s_switch, lv_color_hex(MUSIC_SELECTED), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(s_switch, lv_color_hex(MUSIC_MINT), LV_PART_KNOB | LV_STATE_CHECKED);
    if (settings.enabled) lv_obj_add_state(s_switch, LV_STATE_CHECKED);
    lv_obj_add_event_cb(s_switch, toggle_eq, LV_EVENT_VALUE_CHANGED, NULL);
}

static void timer_clicked(lv_event_t *event)
{
    (void)event;
    if (!lvgl_port_touch_moved()) clock_ui_show(CLOCK_STOP, menu_swipe);
}

void local_eq_ui_show(void)
{
    if (s_page) return;
    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(menu_swipe);
    s_page = panel(lv_scr_act(), 460, 460, 0, MUSIC_BG);
    lv_obj_set_style_radius(s_page, 0, 0);
    s_menu = panel(s_page, 460, 460, 0, MUSIC_BG);
    lv_obj_set_style_radius(s_menu, 0, 0);
    add_back(s_menu);
    label(s_menu, font_ttf_get() ? "播放菜单" : "Player", text_font(), 0, -198, MUSIC_MINT);
    for (int slot = 0; slot < 4; ++slot) {
        int center_x = slot % 2 ? 106 : -106;
        int center_y = slot < 2 ? -75 : 119;
        lv_obj_t *cell = panel(s_menu, 200, 182, center_y, slot < 2 ? MUSIC_SURFACE : MUSIC_INACTIVE);
        lv_obj_align(cell, LV_ALIGN_CENTER, center_x, center_y);
        lv_obj_set_clickable(cell, slot < 2);
        if (slot >= 2) continue;
        lv_obj_set_style_border_width(cell, 1, 0);
        lv_obj_set_style_border_color(cell, lv_color_hex(MUSIC_LINE), 0);
        lv_obj_set_style_bg_color(cell, lv_color_hex(MUSIC_PRESSED), LV_STATE_PRESSED);
        label(cell, slot ? LV_SYMBOL_BELL : LV_SYMBOL_AUDIO, &lv_font_montserrat_40,
              0, -28, slot ? MUSIC_MINT : MUSIC_SKY);
        label(cell, slot ? (font_ttf_get() ? "定时播放" : "Timer") : "EQ",
              slot ? text_font() : &lv_font_montserrat_26, 0, 34, MUSIC_WHITE);
        lv_obj_add_event_cb(cell, slot ? timer_clicked : show_editor, LV_EVENT_CLICKED, NULL);
    }
    build_editor(local_eq_get());
}
