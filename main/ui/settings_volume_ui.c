/**
 * @file settings_volume_ui.c
 * @brief 设置 → 音量：主音量 + 最大/最小 dB 三段行程
 *
 * 交互：点一行选中它（选中行描边变青色），再按音量键上下调。
 * 主音量每次走 VOLUME_STEP_SHORT（5 级），两个 dB 端点每次走 1dB ——
 * dB 端点本来就是"粗调量程"，1dB 已经够细（CS43131 的寄存器步进是 0.5dB）。
 *
 * 为什么要有这两个端点：以前 0~100 级固定铺在 0 ~ -60dB 上，满响 0dB 很容易削顶，
 * 而默认音量 50 级只有 -30dB（对高灵敏度耳机已经偏小）。现在默认 -12 ~ -60dB，
 * 同一档位听感更响、上限又安全，用户可以自己把量程调成"安静模式"。
 */
#include "ui/music_palette.h"
#include "ui/quick_panel.h"
#include "ui/settings_volume_ui.h"

#include <stdio.h>

#include "core/music/volume_control.h"
#include "core/ui/lvgl_port.h"
#include "esp_log.h"
#include "lvgl.h"
#include "ui/font_menu_30.h"
#include "ui/settings_ui.h"

static const char *TAG = "vol_page";

/* ---- 布局（屏幕 460×460） ---- */
#define SCR_W        460
#define SCR_H        460
#define HEAD_H       72
#define ROW_W        412
#define ROW_H        96
#define ROW_GAP      12
#define ROW_RADIUS   UI_THEME(18, 24)
#define LIST_Y       (HEAD_H + 12)   /* 84 */
#define HINT_Y       (LIST_Y + 3 * (ROW_H + ROW_GAP) + 6)

/* ---- 配色（与设置页一致） ---- */
#define COLOR_BG      MUSIC_BG
#define COLOR_ROW     UI_THEME(0x263041, MUSIC_SURFACE)
#define COLOR_ROW_SEL UI_THEME(0x2F3D52, MUSIC_SELECTED)
#define COLOR_TEXT    UI_THEME(0xF2F6FA, MUSIC_WHITE)
#define COLOR_DIM     UI_THEME(0x6C7686, MUSIC_DIM)
#define COLOR_ACCENT  UI_THEME(0x4CC2FF, MUSIC_PRIMARY)
#define COLOR_BORDER  UI_THEME(0x3A4A63, MUSIC_LINE)

/* 三行：0 = 主音量，1 = 最大音量，2 = 最小音量 */
#define ROW_COUNT     3

static lv_obj_t *s_scr;
static lv_obj_t *s_row[ROW_COUNT];
static lv_obj_t *s_value[ROW_COUNT];
static lv_obj_t *s_hint;
static int s_sel;
static bool s_visible;
static bool s_from_list;

/** 把当前值刷到三行右侧 */
static void update_values(void)
{
    char buf[48];

    /* 主音量把"档位 + 实际 dB"一起显示：两个端点改的就是"100 级铺在哪段 dB 上"，
       不显示 dB 的话看不出这层关系，容易误以为是两档预设音量。 */
    if (volume_control_get() <= 0) {
        snprintf(buf, sizeof(buf), "0%%  静音");
    } else {
        snprintf(buf, sizeof(buf), "%d%%  %d dB", volume_control_get(),
                 volume_control_level_to_db(volume_control_get()));
    }
    lv_label_set_text(s_value[0], buf);

    snprintf(buf, sizeof(buf), "%d dB", volume_control_get_max_db());
    lv_label_set_text(s_value[1], buf);

    snprintf(buf, sizeof(buf), "%d dB", volume_control_get_min_db());
    lv_label_set_text(s_value[2], buf);

    /* 一行说明：这两个端点定义的是"100 级铺满哪段 dB"，不是两档预设 */
    if (s_hint != NULL) {
        snprintf(buf, sizeof(buf), "音量区间 %d ~ %d dB，100 级铺满这段",
                 volume_control_get_min_db(), volume_control_get_max_db());
        lv_label_set_text(s_hint, buf);
    }

    /* 选中行换个底色 + 青色描边，未选中恢复常态 */
    for (int i = 0; i < ROW_COUNT; i++) {
        const bool sel = (i == s_sel);
        lv_obj_set_style_bg_color(s_row[i], lv_color_hex(sel ? COLOR_ROW_SEL : COLOR_ROW), 0);
        lv_obj_set_style_border_color(s_row[i], lv_color_hex(sel ? COLOR_ACCENT : COLOR_BORDER), 0);
        lv_obj_set_style_border_opa(s_row[i], sel ? LV_OPA_COVER : LV_OPA_50, 0);
        lv_obj_set_style_text_color(s_value[i], lv_color_hex(sel ? COLOR_ACCENT : COLOR_TEXT), 0);
    }
}

static void row_clicked_cb(lv_event_t *e)
{
    if (lvgl_port_touch_moved()) {
        return;
    }
    const int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= ROW_COUNT) {
        return;
    }
    s_sel = idx;
    update_values();
}

static void page_swipe_cb(lv_dir_t dir)
{
    if (dir == LV_DIR_BOTTOM || dir == LV_DIR_RIGHT) {
        settings_volume_ui_hide();
    }
}

static void back_clicked_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    settings_volume_ui_hide();
}

/** 建一行：左侧名字、右侧数值 */
static void make_row(int index, const char *name)
{
    lv_obj_t *row = lv_obj_create(s_scr);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, ROW_W, ROW_H);
    lv_obj_align(row, LV_ALIGN_TOP_MID, 0, LIST_Y + index * (ROW_H + ROW_GAP));
    lv_obj_set_style_bg_color(row, lv_color_hex(COLOR_ROW), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, ROW_RADIUS, 0);
    lv_obj_set_style_border_width(row, 2, 0);
    lv_obj_set_style_border_color(row, lv_color_hex(COLOR_BORDER), 0);
    lv_obj_set_style_border_opa(row, LV_OPA_50, 0);
    lv_obj_set_scrollable(row, false);
    lv_obj_set_clickable(row, true);
    lv_obj_add_event_cb(row, row_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)index);

    lv_obj_t *label = lv_label_create(row);
    lv_label_set_text(label, name);
    lv_obj_set_style_text_font(label, &font_menu_30, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 28, 0);

    lv_obj_t *value = lv_label_create(row);
    lv_label_set_text(value, "--");
    lv_obj_set_style_text_font(value, &font_menu_30, 0);
    lv_obj_set_style_text_color(value, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(value, LV_ALIGN_RIGHT_MID, -28, 0);

    s_row[index] = row;
    s_value[index] = value;
}

void settings_volume_ui_show(bool from_list)
{
    if (s_visible) {
        return;
    }
    s_from_list = from_list;
    s_sel = 0;

    s_scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_scr);
    lv_obj_set_size(s_scr, SCR_W, SCR_H);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr, false);
    lv_obj_set_clickable(s_scr, true);

    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(page_swipe_cb);

    lv_obj_t *back = lv_label_create(s_scr);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 18, 20);
    lv_obj_set_clickable(back, true);
    lv_obj_set_ext_click_area(back, 20);
    lv_obj_add_event_cb(back, back_clicked_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = lv_label_create(s_scr);
    lv_label_set_text(title, "音量");
    lv_obj_set_style_text_font(title, &font_menu_30, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 18);

    make_row(0, "主音量");
    make_row(1, "最大音量");
    make_row(2, "最小音量");

    s_hint = lv_label_create(s_scr);
    lv_label_set_text(s_hint, " ");
    lv_obj_set_style_text_font(s_hint, &font_menu_30, 0);
    lv_obj_set_style_text_color(s_hint, lv_color_hex(COLOR_DIM), 0);
    lv_obj_align(s_hint, LV_ALIGN_TOP_MID, 0, HINT_Y);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(s_hint, ROW_W);

    update_values();
    lv_screen_load(s_scr);
    s_visible = true;
    ESP_LOGI(TAG, "音量设置页已打开（%d 级 / %d ~ %d dB）", volume_control_get(),
             volume_control_get_min_db(), volume_control_get_max_db());
}

void settings_volume_ui_hide(void)
{
    if (!s_visible) {
        return;
    }
    s_visible = false;
    lvgl_port_set_swipe_cb(NULL);
    lvgl_port_reset_gesture();

    /* 离开这一页时落盘一次：音量、最大 dB、最小 dB 一起写 */
    (void)volume_control_save();

    if (s_scr != NULL) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    s_hint = NULL;
    for (int i = 0; i < ROW_COUNT; i++) {
        s_row[i] = NULL;
        s_value[i] = NULL;
    }

    settings_ui_show_from(s_from_list);
    ESP_LOGI(TAG, "音量设置页已关闭");
}

bool settings_volume_ui_is_visible(void)
{
    return s_visible;
}

bool settings_volume_ui_handle_key(int delta)
{
    if (!s_visible || quick_panel_visible() || delta == 0) {
        return false;
    }

    /* volume_control_* 内部自己拿 LVGL 锁（主音量还会顺便弹出侧边音量条），
       这里不能先持锁再调它们，否则非递归锁会打死自己。 */
    if (s_sel == 0) {
        (void)volume_control_set(volume_control_get() + delta);
    } else if (s_sel == 1) {
        (void)volume_control_set_max_db(volume_control_get_max_db() + (delta > 0 ? 1 : -1));
    } else {
        (void)volume_control_set_min_db(volume_control_get_min_db() + (delta > 0 ? 1 : -1));
    }

    if (lvgl_port_lock(100)) {
        update_values();
        lvgl_port_unlock();
    }
    return true;
}
