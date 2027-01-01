/* 主菜单页：3×3 网格
 *
 * 入口：本地播放页上滑；出口：下滑或右滑回播放页。
 * 与歌曲列表页同一套视觉：纯黑底、深灰圆角卡片、强调色高亮。
 * 图标用 LVGL 内置符号字体（montserrat_32）。
 */
#include "ui/menu_ui.h"
#include "core/music/volume_control.h"
#include "ui/spectrum_ui.h"
#include "ui/bt_ui.h"
#include "ui/bt_receiver_ui.h"
#include "core/network/wireless_mode.h"
#include "app_settings.h"

#include <string.h>

#include "core/ui/font_ttf.h"
#include "core/ui/lvgl_port.h"
#include "nvs.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "core/hardware/usb_disk.h"
#include "core/hardware/usb_audio.h"
#include "esp_log.h"
#include "lvgl.h"
#include "ui/font_menu_30.h"
#include "ui/list_ui.h"
#include "ui/lyrics_ui.h"
#include "ui/online_ui.h"
#include "ui/player_ui.h"
#include "ui/reader_ui.h"
#include "ui/settings_ui.h"

static const char *TAG = "menu_ui";

/* ---- 布局：3 列 × 3 行，格子 132，间隔 10，左侧留白 22 ---- */
#define SCR_W        460
#define SCR_H        460
#define HEAD_H       56                       /* 顶部标题栏高度 */
#define GRID_COLS    3
#define GRID_ROWS    3
#define CELL_W       132
#define CELL_H       124
#define CELL_GAP     10
#define GRID_X       ((SCR_W - (GRID_COLS * CELL_W + (GRID_COLS - 1) * CELL_GAP)) / 2)   /* = 22 */
#define GRID_Y       (HEAD_H + 4)             /* = 60，三行铺到 452，底部留 8 */
#define CELL_RADIUS  UI_THEME(18, 28)

/* ---- 配色（与列表页一致） ---- */
#include "ui/music_palette.h"
#define COLOR_BG       MUSIC_BG
#define COLOR_CELL_BG  MUSIC_INACTIVE
#define COLOR_CELL_ON  MUSIC_SURFACE
#define COLOR_TEXT     MUSIC_WHITE
#define COLOR_DIM      MUSIC_DIM
#define COLOR_ACCENT   MUSIC_PRIMARY

static lv_obj_t *s_scr;
static lv_obj_t *s_tip;            /* 底部提示条（占位功能的"待接入"回显） */
static lv_timer_t *s_tip_timer;
static bool s_visible;
static lv_obj_t *s_modes;

typedef enum {
    START_QUEUE,
    START_LIBRARY,
    START_PLAYER,
    START_MENU,
    START_COUNT
} startup_page_t;

static const char *const s_page_names[START_COUNT] = {"播放列表", "本地音乐", "播放页", "主菜单"};

static const lv_font_t *menu_font(void)
{
    const lv_font_t *font = font_ttf_get_heading();
    return font ? font : &font_menu_30;
}

static startup_page_t startup_page(void)
{
    nvs_handle_t handle;
    uint8_t page = START_QUEUE;
    if (nvs_open("ui", NVS_READONLY, &handle) == ESP_OK) {
        if (nvs_get_u8(handle, "start_page", &page) != ESP_OK) page = START_QUEUE;
        nvs_close(handle);
    }
    return page < START_COUNT ? (startup_page_t)page : START_QUEUE;
}

void menu_ui_open_startup_page(void)
{
    startup_page_t page = startup_page();
    switch (page) {
    case START_QUEUE: list_ui_show_queue(); break;
    case START_LIBRARY: list_ui_show(NULL); break;
    case START_MENU: menu_ui_show(); break;
    default: break;
    }
    ESP_LOGI(TAG, "启动页面：%s，播放状态：待机", s_page_names[page]);
}

/** 底部提示：1.6 秒后自己消失（一次性定时器，回调里必须清指针） */
static void tip_hide_cb(lv_timer_t *t)
{
    (void)t;
    s_tip_timer = NULL;       /* LVGL 会把这个一次性定时器删掉，别留着悬空指针 */
    if (s_tip != NULL) {
        lv_obj_delete(s_tip);
        s_tip = NULL;
    }
}

static void show_tip(const char *text)
{
    if (s_tip != NULL) {
        lv_obj_delete(s_tip);
        s_tip = NULL;
    }
    if (s_tip_timer != NULL) {
        lv_timer_delete(s_tip_timer);
        s_tip_timer = NULL;
    }

    s_tip = lv_label_create(s_scr);
    lv_label_set_text(s_tip, text);
    lv_obj_set_style_text_font(s_tip, menu_font(), 0);
    lv_obj_set_style_text_color(s_tip, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_set_style_bg_color(s_tip, lv_color_hex(UI_THEME(0x1A1F27, MUSIC_SURFACE)), 0);
    lv_obj_set_style_bg_opa(s_tip, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_tip, 14, 0);
    lv_obj_set_style_pad_hor(s_tip, 18, 0);
    lv_obj_set_style_pad_ver(s_tip, 8, 0);
    lv_obj_align(s_tip, LV_ALIGN_BOTTOM_MID, 0, -8);

    s_tip_timer = lv_timer_create(tip_hide_cb, 1600, NULL);
}

/* 三个"进页面"的回调都是先拆掉菜单屏幕，再开目标页：
   不调 menu_ui_hide()，因为那会先把播放页切回来，紧接着目标页又切走，中间闪一下。 */
static void leave_grid(void)
{
    if (lv_scr_act() == s_scr) lvgl_port_set_swipe_cb(NULL);
    if (s_tip_timer) {
        lv_timer_delete(s_tip_timer);
        s_tip_timer = NULL;
    }
    s_tip = NULL;
    s_modes = NULL;
    if (s_scr != NULL) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    s_visible = false;
}

static void close_modes(void)
{
    lv_obj_delete(s_modes);
    s_modes = NULL;
}

static lv_obj_t *mode_title;
static bool restarting;

static void restart_mode(void *arg)
{
    // Run outside LVGL and the touch IRQ task, with an internal stack for NVS.
    uint8_t choice = (uintptr_t)arg;
    nvs_handle_t handle;
    esp_err_t result = ESP_ERR_TIMEOUT;
    if (lvgl_port_lock(1000)) {
        result = app_settings_save_locked();
        if (result == ESP_OK && boot_mode_get() == BOOT_PLAYER)
            result = wireless_mode_save(wireless_mode_get());
        lvgl_port_unlock();
    }
    if (result == ESP_OK) result = nvs_open("ui", NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_u8(handle, "boot_mode", (uint8_t)choice);
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "mode save failed: %s", esp_err_to_name(result));
        if (lvgl_port_lock(0)) {
            restarting = false;
            if (s_modes) lv_label_set_text(mode_title, "保存失败");
            lvgl_port_unlock();
        }
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "switch mode %u -> %u, restarting", boot_mode_get(), choice);
    if (usb_disk_selected()) usb_disk_prepare_exit();
    vTaskDelay(pdMS_TO_TICKS(120));
    esp_restart();
}

static void mode_clicked(lv_event_t *event)
{
    if (restarting || lvgl_port_touch_moved()) return;
    uintptr_t choice = (uintptr_t)lv_event_get_user_data(event);
    if (choice >= BOOT_MODE_COUNT || choice == boot_mode_get()) {
        close_modes();
        return;
    }
    restarting = true;
    lv_label_set_text(mode_title, "正在重启");
    if (xTaskCreatePinnedToCore(restart_mode, "mode_restart", 6144, (void *)choice,
                                6, NULL, 0) != pdPASS) {
        restarting = false;
        lv_label_set_text(mode_title, "内存不足，请重试");
    }
}

static void modes_clicked(lv_event_t *event)
{
    if ((event && lvgl_port_touch_moved()) || s_modes) return;
    unsigned selected = boot_mode_get();
    s_modes = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(s_modes);
    lv_obj_set_size(s_modes, SCR_W, SCR_H);
    lv_obj_set_scrollable(s_modes, false);
    lv_obj_set_style_bg_color(s_modes, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_modes, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(s_modes, selected != BOOT_PLAYER ? &font_menu_30 : menu_font(), 0);
    lv_obj_set_style_text_color(s_modes, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_t *title = lv_label_create(s_modes);
    mode_title = title;
    lv_label_set_text(title, "启动模式");
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 18);
    lv_obj_t *back = lv_label_create(s_modes);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_set_clickable(back, true);
    lv_obj_set_ext_click_area(back, 18);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 24, 22);
    lv_obj_add_event_cb(back, mode_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)BOOT_MODE_COUNT);
    const char *names[] = {"播放器", "USB", "UAC", "BT RX"};
    const char *icons[] = {LV_SYMBOL_AUDIO, LV_SYMBOL_USB, LV_SYMBOL_VOLUME_MAX, LV_SYMBOL_BLUETOOTH};
    for (uintptr_t i = 0; i < BOOT_MODE_COUNT; ++i) {
        lv_obj_t *cell = lv_obj_create(s_modes);
        lv_obj_remove_style_all(cell);
        lv_obj_set_size(cell, 202, 176);
        lv_obj_set_pos(cell, 22 + (i % 2) * 214, 74 + (i / 2) * 188);
        lv_obj_set_scrollable(cell, false);
        lv_obj_set_style_radius(cell, CELL_RADIUS, 0);
        lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(cell, lv_color_hex(i == selected ? UI_THEME(MUSIC_SELECTED, MUSIC_PRIMARY) :
                                  i < BOOT_MODE_COUNT ? COLOR_CELL_ON : COLOR_CELL_BG), 0);
        lv_obj_set_clickable(cell, i < BOOT_MODE_COUNT);
        if (i >= BOOT_MODE_COUNT) continue;
        lv_obj_t *name = lv_label_create(cell);
        lv_obj_set_clickable(name, false);
        lv_label_set_text(name, names[i]);
        if (i) lv_obj_set_style_text_font(name, &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(name, lv_color_hex(i == selected ? UI_THEME(COLOR_ACCENT, MUSIC_INK) : COLOR_TEXT), 0);
        lv_obj_align(name, LV_ALIGN_CENTER, 0, 28);
        lv_obj_t *icon = lv_label_create(cell);
        lv_obj_set_style_text_font(icon, &lv_font_montserrat_40, 0);
        lv_obj_set_clickable(icon, false);
        lv_obj_set_style_text_color(icon, lv_color_hex(UI_THEME(COLOR_TEXT, i == selected ? MUSIC_INK : MUSIC_PRIMARY)), 0);
        lv_label_set_text(icon, icons[i]);
        lv_obj_align(icon, LV_ALIGN_CENTER, 0, -24);
        lv_obj_set_style_bg_color(cell, lv_color_hex(i == selected && music_theme_md3() ? MUSIC_ON_SELECTED : MUSIC_PRESSED), LV_STATE_PRESSED);
        lv_obj_add_event_cb(cell, mode_clicked, LV_EVENT_CLICKED, (void *)i);
    }
}

static lv_obj_t *speed, *cable_hint, *uac_plot, *uac_volume, *uac_volume_icon;
static uint32_t last_tick;
static bool usb_error;

static void usb_swipe(lv_dir_t dir)
{
    if (dir == LV_DIR_TOP && !s_modes) modes_clicked(NULL);
    else if (s_modes && (dir == LV_DIR_BOTTOM || dir == LV_DIR_RIGHT)) close_modes();
}

#define UAC_VOLUME_VISIBLE_MS 1500

static void hide_uac_volume(void)
{
    lv_obj_add_flag(uac_volume, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(uac_volume_icon, LV_OBJ_FLAG_HIDDEN);
}

static void update_uac_volume(lv_timer_t *timer)
{
    static unsigned seen_revision;
    static uint32_t last_change;
    unsigned revision = usb_audio_volume_revision();
    if (revision != seen_revision) {
        seen_revision = revision;
        if (!usb_error && usb_audio_attached()) {
            last_change = lv_tick_get();
            lv_obj_remove_flag(uac_volume, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(uac_volume_icon, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (lv_obj_has_flag(uac_volume, LV_OBJ_FLAG_HIDDEN)) return;
    if (usb_error || !usb_audio_attached() || lv_tick_elaps(last_change) >= UAC_VOLUME_VISIBLE_MS) {
        hide_uac_volume();
        return;
    }

    int position = usb_audio_volume_position();
    if (position != lv_slider_get_value(uac_volume))
        lv_slider_set_value(uac_volume, position, LV_ANIM_ON);
    int reg = volume_control_usb_readback();
    const char *icon = reg == -1 ? LV_SYMBOL_MUTE : reg < 0 ? LV_SYMBOL_WARNING :
                       position < USB_AUDIO_VOLUME_STEPS / 2 ? LV_SYMBOL_VOLUME_MID : LV_SYMBOL_VOLUME_MAX;
    if (strcmp(icon, lv_label_get_text(uac_volume_icon))) {
        lv_label_set_text(uac_volume_icon, icon);
        lv_color_t color = lv_color_hex(reg < 0 ? MUSIC_DIM : COLOR_ACCENT);
        lv_obj_set_style_bg_color(uac_volume, color, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(uac_volume, color, LV_PART_KNOB);
    }
}

static void create_uac_volume(lv_obj_t *screen)
{
    uac_volume_icon = lv_label_create(screen);
    lv_obj_set_style_text_font(uac_volume_icon, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(uac_volume_icon, lv_color_hex(COLOR_TEXT), 0);
    lv_label_set_text(uac_volume_icon, "");
    lv_obj_align(uac_volume_icon, LV_ALIGN_TOP_LEFT, 84, 324);

    uac_volume = lv_slider_create(screen);
    lv_obj_remove_style_all(uac_volume);
    lv_obj_set_clickable(uac_volume, false);
    lv_obj_remove_flag(uac_volume, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_set_size(uac_volume, 253, 8);
    lv_obj_align(uac_volume, LV_ALIGN_TOP_LEFT, 116, 331);
    lv_obj_set_style_bg_color(uac_volume, lv_color_hex(MUSIC_LINE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(uac_volume, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(uac_volume, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(uac_volume, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_radius(uac_volume, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(uac_volume, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_radius(uac_volume, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(uac_volume, 5, LV_PART_KNOB);
    lv_obj_set_style_anim_duration(uac_volume, 80, LV_PART_MAIN);
    lv_slider_set_range(uac_volume, 0, USB_AUDIO_VOLUME_STEPS);
    lv_slider_set_value(uac_volume, usb_audio_volume_position(), LV_ANIM_OFF);
    hide_uac_volume();
    lv_timer_create(update_uac_volume, 40, NULL);
}

static void update_rate(lv_timer_t *timer)
{
    if (usb_error) return;
    if (boot_mode_get() == BOOT_UAC) {
        if (usb_audio_attached() || usb_audio_streaming()) lv_obj_add_flag(cable_hint, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(cable_hint, LV_OBJ_FLAG_HIDDEN);
        const char *status = usb_audio_status();
        if (strcmp(status, lv_label_get_text(speed))) lv_label_set_text(speed, status);
        return;
    }
    uint32_t elapsed = lv_tick_elaps(last_tick);
    if (!elapsed) return;
    last_tick = lv_tick_get();
    unsigned rate = (uint64_t)usb_disk_take_bytes() * 100 / elapsed / 1000;
    if (usb_disk_ejected()) lv_label_set_text(speed, "Ejected");
    else lv_label_set_text_fmt(speed, "%u.%02u MB/s", rate / 100, rate % 100);
}

void menu_ui_usb_screen(void)
{
    lv_obj_t *screen = lv_scr_act();
    lv_obj_set_style_bg_color(screen, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_scrollable(screen, false);
    if (boot_mode_get() == BOOT_BT_RECEIVER) {
        bt_receiver_ui_create(screen);
        lvgl_port_set_swipe_cb(usb_swipe);
        return;
    }
    speed = lv_label_create(screen);
    lv_obj_set_style_text_font(speed, &lv_font_montserrat_40, 0);
    lv_obj_set_style_text_color(speed, lv_color_hex(COLOR_ACCENT), 0);
    if (boot_mode_get() == BOOT_UAC) {
        lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
        lv_label_set_text(speed, "Connect USB");
        lv_obj_align(speed, LV_ALIGN_TOP_MID, 0, 54);
        uac_plot = spectrum_ui_create(screen, 118);
        if (!uac_plot) ESP_LOGW(TAG, "UAC spectrum unavailable");
        lv_obj_t *format = lv_label_create(screen);
        lv_obj_set_style_text_font(format, &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(format, lv_color_hex(COLOR_TEXT), 0);
        lv_label_set_text_fmt(format, "UAC 2.0   /   24 bit   /   %s kHz",
                              usb_audio_rate() == 88200 ? "88.2" : usb_audio_rate() == 96000 ? "96" : "48");
        lv_obj_align(format, LV_ALIGN_TOP_MID, 0, 18);
        create_uac_volume(screen);
        cable_hint = lv_label_create(screen);
        lv_obj_set_style_text_font(cable_hint, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(cable_hint, lv_color_hex(COLOR_TEXT), 0);
        lv_label_set_text(cable_hint, "Not detected? Flip the USB-C plug");
        lv_obj_align(cable_hint, LV_ALIGN_TOP_MID, 0, 348);
        lv_obj_t *hint = lv_label_create(screen);
        lv_obj_set_style_text_font(hint, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(COLOR_TEXT), 0);
        lv_label_set_text(hint, LV_SYMBOL_UP "  Swipe up for boot modes");
        lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -36);
    } else {
        lv_label_set_text(speed, "0.00 MB/s");
        lv_obj_center(speed);
    }
    last_tick = lv_tick_get();
    lv_timer_create(update_rate, 500, NULL);
    lvgl_port_set_swipe_cb(usb_swipe);
}

void menu_ui_usb_error(void)
{
    if (boot_mode_get() == BOOT_BT_RECEIVER) {
        bt_receiver_ui_error();
        return;
    }
    usb_error = true;
    if (uac_plot) {
        lv_obj_delete(uac_plot);
        uac_plot = NULL;
    }
    lv_label_set_text(speed, boot_mode_get() == BOOT_UAC ? "UAC error" : "USB / SD error");
}

static void local_music_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    ESP_LOGI(TAG, "点击：本地音乐");
    leave_grid();
    list_ui_show_from(NULL, LIST_ORIGIN_GRID_MENU);
}

static void bluetooth_cb(lv_event_t *event)
{
    if (lvgl_port_touch_moved()) return;
    if (!wireless_enabled()) show_tip("请切换至射频模式");
    else if (!wireless_radio_enabled(WIRELESS_BT)) show_tip("请在无线通信中开启蓝牙");
    else bt_ui_open(event);
}

static void online_music_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    if (!wireless_enabled()) {
        show_tip("请切换至射频模式");
        return;
    }
    if (!wireless_radio_enabled(WIRELESS_WIFI)) {
        show_tip("请在无线通信中开启 Wi-Fi");
        return;
    }
    ESP_LOGI(TAG, "点击：在线音乐");
    leave_grid();
    online_ui_show();
}

static void reader_clicked(lv_event_t *event)
{
    (void)event;
    if (lvgl_port_touch_moved()) return;
    leave_grid();
    reader_ui_show();
}

static void settings_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    ESP_LOGI(TAG, "点击：设置（播放设置）");
    leave_grid();
    settings_ui_show_from(false);
}

/** 主菜单的手势：下滑或右滑回播放页 */
static void menu_swipe_cb(lv_dir_t dir)
{
    if (dir == LV_DIR_BOTTOM || dir == LV_DIR_RIGHT) {
        if (s_modes) close_modes();
        else menu_ui_hide();
    }
}

/** 建一个格子：图标在上、文字在下；enabled 决定它能不能点 */
static lv_obj_t *make_cell(int col, int row, const char *symbol, const char *text, bool enabled,
                           lv_event_cb_t cb)
{
    lv_obj_t *cell = lv_obj_create(s_scr);
    lv_obj_remove_style_all(cell);
    lv_obj_set_size(cell, CELL_W, CELL_H);
    lv_obj_set_pos(cell, GRID_X + col * (CELL_W + CELL_GAP), GRID_Y + row * (CELL_H + CELL_GAP));
    lv_obj_set_style_bg_color(cell, lv_color_hex(enabled ? COLOR_CELL_ON : COLOR_CELL_BG), 0);
    lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(cell, CELL_RADIUS, 0);
    if (!music_theme_md3()) {
        lv_obj_set_style_border_width(cell, enabled ? 1 : 0, 0);
        lv_obj_set_style_border_color(cell, lv_color_hex(MUSIC_LINE), 0);
        lv_obj_set_style_border_opa(cell, LV_OPA_COVER, 0);
    }
    if (enabled) {
        lv_obj_set_style_bg_color(cell, lv_color_hex(MUSIC_PRESSED), LV_STATE_PRESSED);
    }
    lv_obj_set_scrollable(cell, false);
    lv_obj_set_clickable(cell, enabled);

    lv_obj_t *icon = lv_label_create(cell);
    lv_label_set_text(icon, symbol);
    lv_obj_set_style_text_font(icon, &lv_font_montserrat_32, 0); /* 内置符号字体 */
    if (music_theme_md3()) {
        const uint32_t tint[] = {MUSIC_ON_SELECTED, MUSIC_TERTIARY, MUSIC_SECONDARY};
        const uint32_t fill[] = {MUSIC_SELECTED, MUSIC_TERTIARY_BG, MUSIC_SECONDARY_BG};
        lv_obj_set_style_text_color(icon, lv_color_hex(enabled ? tint[col] : MUSIC_DIM), 0);
        if (enabled) {
            lv_obj_set_style_bg_color(icon, lv_color_hex(fill[col]), 0);
            lv_obj_set_style_bg_opa(icon, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(icon, LV_RADIUS_CIRCLE, 0);
        }
        lv_obj_set_style_pad_hor(icon, 19, 0);
        lv_obj_set_style_pad_ver(icon, 6, 0);
        lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 13);
    } else {
        const uint32_t tint = row == 0 ? (col == 0 ? MUSIC_SKY : col == 1 ? MUSIC_MINT : MUSIC_LILAC)
                                       : MUSIC_MUTED;
        lv_obj_set_style_text_color(icon, lv_color_hex(enabled ? tint : COLOR_DIM), 0);
        lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 18);
    }

    lv_obj_t *label = lv_label_create(cell);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, menu_font(), 0);
    lv_obj_set_style_text_color(label, lv_color_hex(enabled ? COLOR_TEXT : COLOR_DIM), 0);
    lv_obj_align(label, LV_ALIGN_BOTTOM_MID, 0, -16);

    if (enabled && cb != NULL) {
        lv_obj_add_event_cb(cell, cb, LV_EVENT_CLICKED, NULL);
    }
    return cell;
}

void menu_ui_show(void)
{
    if (s_visible) {
        return;
    }
    /* 别的页面开着就别再压一层菜单上来：菜单是整屏独立屏幕，
       叠上去会把下面的列表/歌词盖住，而且手势回调被换成 menu_swipe_cb
       （只认下滑和右滑），用户会觉得"上划左划都失效"。 */
    if (list_ui_is_visible() || lyrics_ui_is_visible() || online_ui_is_visible() ||
        settings_ui_is_visible()) {
        ESP_LOGW(TAG, "已有页面在前台，忽略本次打开主菜单");
        return;
    }

    s_scr = lv_obj_create(NULL); /* 独立屏幕：播放页整个退出渲染树，切换才不拖帧 */
    lv_obj_remove_style_all(s_scr);
    lv_obj_set_size(s_scr, SCR_W, SCR_H);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr, false);
    lv_obj_set_clickable(s_scr, true);

    lvgl_port_reset_gesture();   /* 上来这一手已经用掉了，别让它影响菜单页的第一手 */
    lvgl_port_set_swipe_cb(menu_swipe_cb);

    /* 顶部标题 */
    lv_obj_t *title = lv_label_create(s_scr);
    lv_label_set_text(title, "主菜单");
    lv_obj_set_style_text_font(title, menu_font(), 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    /* 第一行：三个能用的入口 */
    make_cell(0, 0, LV_SYMBOL_AUDIO, "本地音乐", true, local_music_cb);
    make_cell(1, 0, LV_SYMBOL_WIFI, "在线音乐", true, online_music_cb);
    make_cell(2, 0, LV_SYMBOL_SETTINGS, "设置", true, settings_cb);
    make_cell(0, 1, LV_SYMBOL_IMAGE, "图片", false, NULL);
    make_cell(1, 1, LV_SYMBOL_VIDEO, "视频", false, NULL);
    make_cell(2, 1, LV_SYMBOL_FILE, "小说", true, reader_clicked);
    make_cell(0, 2, LV_SYMBOL_BLUETOOTH, "蓝牙", true, bluetooth_cb);
    make_cell(1, 2, LV_SYMBOL_DRIVE, "存储", false, NULL);
    make_cell(2, 2, LV_SYMBOL_POWER, "启动模式", true, modes_clicked);

    lv_screen_load(s_scr);
    s_visible = true;
    ESP_LOGI(TAG, "主菜单已打开（3x3）");
}

void menu_ui_hide(void)
{
    if (!s_visible) {
        return;
    }
    player_ui_resume();
    leave_grid();
    ESP_LOGI(TAG, "主菜单已关闭");
}

bool menu_ui_is_visible(void)
{
    return s_visible && lv_scr_act() == s_scr;
}
