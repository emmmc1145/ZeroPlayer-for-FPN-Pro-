#include "ui/bt_receiver_ui.h"
#include "ui/music_palette.h"
#include "core/ui/font_ttf.h"
#include "core/network/bt_receiver.h"
#include "core/ui/lvgl_port.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static lv_obj_t *state, *title, *artist, *cover, *fallback, *play_icon;
static lv_img_dsc_t art;
static uint8_t *pixels;
static uint32_t shown_track, last_tick;
static unsigned rotation_ms;
static bool startup_error;

static lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_label_set_text(obj, text);
    return obj;
}

static lv_obj_t *circle(lv_obj_t *parent, int size, uint32_t color)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj, size, size);
    lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(obj, false);
    lv_obj_set_clickable(obj, false);
    lv_obj_center(obj);
    return obj;
}

static void key_clicked(lv_event_t *e)
{
    if (!lvgl_port_touch_moved()) bt_receiver_key((bt_receiver_key_t)(uintptr_t)lv_event_get_user_data(e));
}

static lv_obj_t *key(lv_obj_t *screen, bt_receiver_key_t action, const char *symbol, int x, int y)
{
    lv_obj_t *obj = circle(screen, 58, MUSIC_SURFACE);
    lv_obj_align(obj, LV_ALIGN_CENTER, x, y);
    lv_obj_set_clickable(obj, true);
    lv_obj_set_style_bg_color(obj, lv_color_hex(MUSIC_PRESSED), LV_STATE_PRESSED);
    lv_obj_add_event_cb(obj, key_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    lv_obj_t *icon = label(obj, symbol, &lv_font_montserrat_24, MUSIC_PRIMARY);
    lv_obj_center(icon);
    return icon;
}

static void set_label(lv_obj_t *obj, const char *text)
{
    if (strcmp(lv_label_get_text(obj), text)) lv_label_set_text(obj, text);
}

static void clear_art(void)
{
    lv_obj_add_flag(cover, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(fallback, LV_OBJ_FLAG_HIDDEN);
    if (pixels) lv_img_cache_invalidate_src(&art);
    free(pixels);
    pixels = NULL;
    art.data = NULL;
    rotation_ms = 0;
}

static void tick(lv_timer_t *timer)
{
    bt_receiver_view_t view;
    bt_receiver_view(&view);
    set_label(state, startup_error || view.failed ? "Bluetooth error" :
              view.connected ? (view.playing ? "Playing" : "Connected") : "Pair with FakePod S31 BT");
    set_label(title, view.title);
    set_label(artist, view.artist);
    set_label(play_icon, view.playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    if (shown_track != view.track || (!view.connected && pixels)) {
        clear_art();
        shown_track = view.track;
    }
    uint32_t track = 0;
    uint8_t *fresh = bt_receiver_take_art(&track);
    if (fresh && track == shown_track && view.connected) {
        clear_art();
        pixels = fresh;
        art.data = pixels;
        lv_img_set_src(cover, &art);
        lv_obj_center(cover);
        lv_obj_remove_flag(cover, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(fallback, LV_OBJ_FLAG_HIDDEN);
    } else free(fresh);
    uint32_t elapsed = lv_tick_elaps(last_tick);
    last_tick = lv_tick_get();
    if (view.playing) {
        if (elapsed > 120) elapsed = 120;
        rotation_ms = (rotation_ms + elapsed) % 12000;
    }
    if (pixels) lv_img_set_angle(cover, rotation_ms * 3600 / 12000);
}

void bt_receiver_ui_create(lv_obj_t *screen)
{
    lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
    lv_obj_set_scrollable(screen, false);
    lv_obj_t *heading = label(screen, LV_SYMBOL_BLUETOOTH "  Bluetooth Audio", &lv_font_montserrat_26, MUSIC_PRIMARY);
    lv_obj_align(heading, LV_ALIGN_TOP_MID, 0, 24);
    state = label(screen, "Pair with FakePod S31 BT", &lv_font_montserrat_20, MUSIC_MUTED);
    lv_obj_align(state, LV_ALIGN_TOP_MID, 0, 60);
    lv_obj_t *record = circle(screen, 224, 0x15171f);
    lv_obj_align(record, LV_ALIGN_CENTER, 0, -22);
    for (int size = 212; size >= 166; size -= 12) {
        lv_obj_t *groove = circle(record, size, 0x15171f);
        lv_obj_set_style_border_width(groove, 1, 0);
        lv_obj_set_style_border_color(groove, lv_color_hex(0x282c37), 0);
    }
    fallback = circle(record, BT_RECORD_ART_SIZE, 0xe63752);
    lv_obj_t *note = label(fallback, LV_SYMBOL_AUDIO, &lv_font_montserrat_32, 0xffecee);
    lv_obj_center(note);
    cover = lv_img_create(record);
    lv_obj_add_flag(cover, LV_OBJ_FLAG_HIDDEN);
    art.header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
    art.header.w = art.header.h = BT_RECORD_ART_SIZE;
    art.data_size = BT_RECORD_ART_SIZE * BT_RECORD_ART_SIZE * 3;

    key(screen, BT_RX_PREV, LV_SYMBOL_PREV, -162, -22);
    key(screen, BT_RX_NEXT, LV_SYMBOL_NEXT, 162, -22);
    play_icon = key(screen, BT_RX_PLAY_PAUSE, LV_SYMBOL_PLAY, 0, 184);
    const lv_font_t *font = font_ttf_get();
    title = label(screen, "", font ? font : &lv_font_montserrat_24, MUSIC_WHITE);
    artist = label(screen, "", font ? font : &lv_font_montserrat_20, MUSIC_MUTED);
    lv_obj_set_width(title, 410);
    lv_obj_set_width(artist, 410);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_align(artist, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_label_set_long_mode(artist, LV_LABEL_LONG_DOT);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 321);
    lv_obj_align(artist, LV_ALIGN_TOP_MID, 0, 352);
    lv_obj_t *hint = label(screen, LV_SYMBOL_UP "  Boot modes", &lv_font_montserrat_20, MUSIC_MUTED);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_LEFT, 48, -35);
    last_tick = lv_tick_get();
    lv_timer_create(tick, 55, NULL);
}

void bt_receiver_ui_error(void)
{
    startup_error = true;
}
