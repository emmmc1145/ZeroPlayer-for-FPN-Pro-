#include "ui/clock_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "core/hardware/board_clock.h"
#include "core/music/music_player.h"
#include "core/network/wifi_mgr.h"
#include "core/network/wireless_mode.h"
#include "core/ui/font_ttf.h"
#include "ui/music_palette.h"
#include "esp_log.h"

#define DAY_SECONDS 86400
#define BEIJING_OFFSET (8 * 3600)

static lv_obj_t *s_page;
static lv_obj_t *s_live;
static lv_obj_t *s_message;
static lv_obj_t *s_fields[5];
static lv_timer_t *s_timer;
static lvgl_port_swipe_cb_t s_return;
static clock_page_t s_mode;
static int s_values[5];
static time_t s_now;
static time_t s_deadline;
static bool s_valid;
static bool s_syncing;
static uint32_t s_generation;
static uint32_t s_requested;

static const char *tr(const char *cn, const char *en)
{
    return font_ttf_get() ? cn : en;
}

static lv_obj_t *caption(lv_obj_t *parent, const char *text, int center_x, int center_y,
                         const lv_font_t *font, uint32_t color)
{
    lv_obj_t *item = lv_label_create(parent);
    if (!font) font = font_ttf_get();
    lv_obj_set_style_text_font(item, font ? font : &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(item, lv_color_hex(color), 0);
    lv_label_set_text(item, text);
    lv_obj_align(item, LV_ALIGN_CENTER, center_x, center_y);
    return item;
}

static void button(const char *text, int center_x, int center_y, int width, const lv_font_t *font,
                   lv_event_cb_t callback, int arg, bool primary)
{
    lv_obj_t *item = lv_obj_create(s_page);
    lv_obj_remove_style_all(item);
    lv_obj_set_size(item, width, 52);
    lv_obj_align(item, LV_ALIGN_CENTER, center_x, center_y);
    lv_obj_set_scrollable(item, false);
    lv_obj_set_style_radius(item, 16, 0);
    lv_obj_set_style_bg_opa(item, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(item, lv_color_hex(primary ? MUSIC_SELECTED : MUSIC_SURFACE), 0);
    lv_obj_set_style_bg_color(item, lv_color_hex(MUSIC_PRESSED), LV_STATE_PRESSED);
    caption(item, text, 0, 0, font, primary ? MUSIC_MINT : MUSIC_WHITE);
    lv_obj_add_event_cb(item, callback, LV_EVENT_CLICKED, (void *)(intptr_t)arg);
    if (arg) lv_obj_add_event_cb(item, callback, LV_EVENT_LONG_PRESSED_REPEAT, (void *)(intptr_t)arg);
}

static void message(const char *text, bool failed)
{
    if (!s_page) return;
    lv_label_set_text(s_message, text);
    lv_obj_set_style_text_color(s_message, lv_color_hex(failed ? 0xff9988 : MUSIC_MINT), 0);
}

static void read_clock(void)
{
    esp_err_t err = board_clock_read(&s_now);
    s_valid = err == ESP_OK;
    if (!s_page) return;
    if (!s_valid) {
        lv_label_set_text(s_live, err == ESP_ERR_INVALID_STATE ?
                          tr("时钟无效，请先校时", "Set clock first") : tr("时钟读取失败", "RTC read failed"));
        return;
    }
    struct tm date;
    gmtime_r(&s_now, &date);
    char text[40];
    strftime(text, sizeof(text), "%Y-%m-%d   %H:%M:%S", &date);
    if (strcmp(lv_label_get_text(s_live), text)) lv_label_set_text(s_live, text);
}

static void load_values(time_t wall)
{
    struct tm date;
    gmtime_r(&wall, &date);
    s_values[0] = date.tm_year + 1900;
    s_values[1] = date.tm_mon + 1;
    s_values[2] = date.tm_mday;
    s_values[3] = date.tm_hour;
    s_values[4] = date.tm_min;
    for (int index = s_mode == CLOCK_STOP ? 3 : 0; index < 5; ++index) {
        lv_label_set_text_fmt(s_fields[index], "%02d", s_values[index]);
    }
}

static time_t next_stop(void)
{
    time_t target = s_now - s_now % DAY_SECONDS + s_values[3] * 3600 + s_values[4] * 60;
    return target <= s_now ? target + DAY_SECONDS : target;
}

static void stop_info(time_t target, bool active)
{
    struct tm date;
    gmtime_r(&target, &date);
    char text[80];
    snprintf(text, sizeof(text), "%s %02d-%02d  %02d:%02d",
             active ? tr("已设停止", "Stop set") : tr("待设停止", "Set stop"),
             date.tm_mon + 1, date.tm_mday, date.tm_hour, date.tm_min);
    message(text, false);
}

static void adjust(lv_event_t *event)
{
    if (lvgl_port_touch_moved() || (s_syncing && s_mode != CLOCK_STOP)) return;
    int arg = (int)(intptr_t)lv_event_get_user_data(event);
    int index = abs(arg) - 1;
    const int minimum[] = {2000, 1, 1, 0, 0};
    const int maximum[] = {2099, 12, board_clock_month_days(s_values[0], s_values[1]), 23, 59};
    int value = s_values[index] + (arg > 0 ? 1 : -1);
    if (value > maximum[index]) value = minimum[index];
    if (value < minimum[index]) value = maximum[index];
    s_values[index] = value;
    lv_label_set_text_fmt(s_fields[index], "%02d", value);
    if (s_mode == CLOCK_STOP) {
        if (s_valid) stop_info(next_stop(), false);
    } else {
        int days = board_clock_month_days(s_values[0], s_values[1]);
        if (s_values[2] > days) {
            s_values[2] = days;
            lv_label_set_text_fmt(s_fields[2], "%02d", days);
        }
        message(tr("保存时秒数归零", "Seconds reset on save"), false);
    }
}

static void commit_clock(time_t wall)
{
    esp_err_t err = board_clock_write(wall);
    read_clock();
    ESP_LOGI("clock", "PCF85063 写入校验: %s", esp_err_to_name(err));
    if (!s_page || s_mode == CLOCK_STOP) return;
    if (err != ESP_OK) {
        message(tr("时钟写入失败", "RTC write failed"), true);
        return;
    }
    load_values(wall);
    message(tr("北京时间已保存", "Beijing time saved"), false);
}

static void tick(lv_timer_t *timer)
{
    if (s_syncing && wifi_mgr_time_generation() != s_generation) {
        s_syncing = false;
        wifi_mgr_release();
        commit_clock(time(NULL) + BEIJING_OFFSET);
    } else if (s_syncing && lv_tick_elaps(s_requested) >= 25000) {
        s_syncing = false;
        wifi_mgr_release();
        if (s_page && s_mode != CLOCK_STOP) message(tr("对时超时，请检查网络", "Sync timeout"), true);
    }
    if (s_page || s_deadline) read_clock();
    if (s_deadline && s_valid && s_now >= s_deadline && music_player_post_stop()) {
        s_deadline = 0;
        if (s_page && s_mode == CLOCK_STOP) message(tr("定时已结束", "Timer ended"), false);
    }
    if (!s_page && !s_deadline && !s_syncing) {
        lv_timer_delete(timer);
        s_timer = NULL;
    }
}

static void sync_clicked(lv_event_t *event)
{
    if ((event && lvgl_port_touch_moved()) || s_syncing) return;
    if (!s_timer) return;
    if (!wireless_radio_enabled(WIRELESS_WIFI)) {
        message(tr("请在无线通信中开启 Wi-Fi", "Enable Wi-Fi in Wireless"), true);
        return;
    }
    s_generation = wifi_mgr_time_generation();
    esp_err_t err = wifi_mgr_request_time();
    if (err != ESP_OK) {
        message(wifi_mgr_has_credentials() ? tr("联网失败，请重试", "Connection failed") :
                tr("请先在设置中连接 Wi-Fi", "Set Wi-Fi in settings"), true);
        return;
    }
    wifi_mgr_retain();
    s_syncing = true;
    s_requested = lv_tick_get();
    message(tr("正在同步北京时间…", "Syncing Beijing time..."), false);
}

static void save_clicked(lv_event_t *event)
{
    (void)event;
    if (lvgl_port_touch_moved()) return;
    if (s_syncing) {
        message(tr("请等待对时完成", "Waiting for sync"), false);
        return;
    }
    if (s_mode != CLOCK_STOP) {
        commit_clock(board_clock_date(s_values[0], s_values[1], s_values[2], s_values[3], s_values[4]));
        return;
    }
    read_clock();
    if (!s_valid) {
        message(tr("请在设置中校时", "Set RTC in Settings"), true);
        return;
    }
    s_deadline = next_stop();
    stop_info(s_deadline, true);
}

static void cancel_clicked(lv_event_t *event)
{
    (void)event;
    if (lvgl_port_touch_moved()) return;
    s_deadline = 0;
    message(tr("定时已关闭", "Timer off"), false);
}

static void close_page(void)
{
    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(s_return);
    lv_obj_delete(s_page);
    s_page = NULL;
}

static void back(lv_event_t *event)
{
    (void)event;
    if (!lvgl_port_touch_moved()) close_page();
}

static void swipe(lv_dir_t direction)
{
    if (direction == LV_DIR_RIGHT || direction == LV_DIR_BOTTOM) close_page();
}

void clock_ui_show(clock_page_t page, lvgl_port_swipe_cb_t return_swipe)
{
    if (s_page) return;
    s_mode = page;
    s_return = return_swipe;
    bool timer = page == CLOCK_STOP;
    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(swipe);
    s_page = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(s_page);
    lv_obj_set_size(s_page, 460, 460);
    lv_obj_set_scrollable(s_page, false);
    lv_obj_set_style_bg_color(s_page, lv_color_hex(MUSIC_BG), 0);
    lv_obj_set_style_bg_opa(s_page, LV_OPA_COVER, 0);
    button(LV_SYMBOL_LEFT, -188, -194, 56, &lv_font_montserrat_24, back, 0, false);
    caption(s_page, timer ? tr("定时停止播放", "Stop playback") : tr("北京时间", "Beijing UTC+8"),
            0, -194, NULL, MUSIC_MINT);
    s_live = caption(s_page, "", 0, -143, NULL, MUSIC_WHITE);
    s_message = caption(s_page, "", 0, 104, NULL, MUSIC_MUTED);
    read_clock();
    static const char *names[] = {"年", "月", "日", "时", "分"};
    static const char *units[] = {"Y", "M", "D", "Hr", "Min"};
    for (int index = timer ? 3 : 0; index < 5; ++index) {
        int center_x = timer ? (index == 3 ? -75 : 75) : (index - 2) * 86;
        caption(s_page, tr(names[index], units[index]), center_x, -103, NULL, MUSIC_MUTED);
        button(LV_SYMBOL_PLUS, center_x, -57, 68, &lv_font_montserrat_20, adjust, index + 1, false);
        s_fields[index] = caption(s_page, "", center_x, -3,
                                  timer ? &lv_font_montserrat_40 : &lv_font_montserrat_26, MUSIC_WHITE);
        button(LV_SYMBOL_MINUS, center_x, 50, 68, &lv_font_montserrat_20, adjust, -index - 1, false);
    }
    if (timer) caption(s_page, ":", 0, -5, &lv_font_montserrat_40, MUSIC_MINT);
    time_t initial = s_valid ? s_now : board_clock_date(2026, 1, 1, 0, 0);
    load_values(timer ? (s_deadline ? s_deadline : initial + 3600) : initial);
    button(timer ? tr("关闭定时", "Cancel") : tr("Wi-Fi 对时", "Wi-Fi sync"),
           -103, 172, 192, NULL, timer ? cancel_clicked : sync_clicked, 0, false);
    button(timer ? tr("设定停止", "Set stop") : tr("保存时间", "Save time"),
           103, 172, 192, NULL, save_clicked, 0, true);
    if (!s_timer) s_timer = lv_timer_create(tick, 400, NULL);
    if (timer) {
        if (s_deadline) stop_info(s_deadline, true);
        else message(tr("定时未开启 · 仅一次", "Off - one shot"), false);
    } else if (s_syncing) message(tr("正在同步北京时间…", "Syncing Beijing time..."), false);
    else message(tr("保存时秒数归零", "Seconds reset on save"), false);
}
