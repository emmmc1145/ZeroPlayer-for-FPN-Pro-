/* 主菜单页：3×3 网格
 *
 * 入口：本地播放页上滑；出口：下滑或右滑回播放页。
 * 与歌曲列表页同一套视觉：纯黑底、深灰圆角卡片、强调色高亮。
 * 图标用 LVGL 内置符号字体（montserrat_32）。
 */
#include "ui/menu_ui.h"

#include <string.h>

#include "core/ui/font_ttf.h"
#include "core/ui/lvgl_port.h"
#include "nvs.h"
#include "esp_log.h"
#include "lvgl.h"
#include "ui/font_menu_30.h"
#include "ui/list_ui.h"
#include "ui/lyrics_ui.h"
#include "ui/online_ui.h"
#include "ui/player_ui.h"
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
#define CELL_RADIUS  18

/* ---- 配色（与列表页一致） ---- */
#include "ui/music_palette.h"
#define COLOR_BG       MUSIC_BG
#define COLOR_CELL_BG  MUSIC_INACTIVE
#define COLOR_CELL_ON  MUSIC_SURFACE
#define COLOR_TEXT     MUSIC_WHITE
#define COLOR_DIM      MUSIC_DIM
#define COLOR_ACCENT   MUSIC_MINT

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
    lv_obj_set_style_bg_color(s_tip, lv_color_hex(0x1A1F27), 0);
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

static void mode_clicked(lv_event_t *event)
{
    if (lvgl_port_touch_moved()) return;
    uintptr_t choice = (uintptr_t)lv_event_get_user_data(event);
    if (choice >= START_COUNT || choice == startup_page()) {
        close_modes();
        return;
    }
    nvs_handle_t handle;
    esp_err_t result = nvs_open("ui", NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_u8(handle, "start_page", (uint8_t)choice);
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    if (result != ESP_OK) {
        show_tip("保存失败，请重试");
        return;
    }
    close_modes();
    show_tip("已保存，下次开机生效");
}

static void modes_clicked(lv_event_t *event)
{
    if (lvgl_port_touch_moved() || s_modes) return;
    startup_page_t selected = startup_page();
    s_modes = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_modes);
    lv_obj_set_size(s_modes, SCR_W, SCR_H);
    lv_obj_set_scrollable(s_modes, false);
    lv_obj_set_style_bg_color(s_modes, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_modes, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(s_modes, menu_font(), 0);
    lv_obj_set_style_text_color(s_modes, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_t *title = lv_label_create(s_modes);
    lv_label_set_text(title, "启动模式");
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 18);
    lv_obj_t *back = lv_label_create(s_modes);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_set_clickable(back, true);
    lv_obj_set_ext_click_area(back, 18);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 24, 22);
    lv_obj_add_event_cb(back, mode_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)START_COUNT);
    for (uintptr_t index = 0; index < START_COUNT; ++index) {
        lv_obj_t *row = lv_obj_create(s_modes);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 412, 76);
        lv_obj_set_pos(row, 24, 82 + index * 90);
        lv_obj_set_scrollable(row, false);
        lv_obj_set_style_radius(row, CELL_RADIUS, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(index == selected ? MUSIC_SELECTED : COLOR_CELL_ON), 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(MUSIC_PRESSED), LV_STATE_PRESSED);
        lv_obj_t *name = lv_label_create(row);
        lv_label_set_text(name, s_page_names[index]);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 24, 0);
        if (index == selected) {
            lv_obj_t *check = lv_label_create(row);
            lv_obj_set_style_text_font(check, &lv_font_montserrat_24, 0);
            lv_obj_set_style_text_color(check, lv_color_hex(COLOR_ACCENT), 0);
            lv_label_set_text(check, LV_SYMBOL_OK);
            lv_obj_align(check, LV_ALIGN_RIGHT_MID, -24, 0);
        }
        lv_obj_add_event_cb(row, mode_clicked, LV_EVENT_CLICKED, (void *)index);
    }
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

static void online_music_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    ESP_LOGI(TAG, "点击：在线音乐");
    leave_grid();
    online_ui_show();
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

/** 文件传输：还没接 USB 存储，先就地回一句 */
static void file_transfer_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    ESP_LOGI(TAG, "点击：文件传输（占位）");
    show_tip("文件传输（USB 存储）：待接入");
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
    lv_obj_set_style_border_width(cell, enabled ? 1 : 0, 0);
    lv_obj_set_style_border_color(cell, lv_color_hex(MUSIC_LINE), 0);
    if (enabled) {
        lv_obj_set_style_bg_color(cell, lv_color_hex(MUSIC_PRESSED), LV_STATE_PRESSED);
    }
    lv_obj_set_style_border_opa(cell, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(cell, false);
    lv_obj_set_clickable(cell, enabled);

    lv_obj_t *icon = lv_label_create(cell);
    lv_label_set_text(icon, symbol);
    lv_obj_set_style_text_font(icon, &lv_font_montserrat_32, 0); /* 内置符号字体 */
    const uint32_t tint = row == 0 ? (col == 0 ? MUSIC_SKY : col == 1 ? MUSIC_MINT : MUSIC_LILAC)
                                   : MUSIC_MUTED;
    lv_obj_set_style_text_color(icon, lv_color_hex(enabled ? tint : COLOR_DIM), 0);
    lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 18);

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
    make_cell(2, 1, LV_SYMBOL_FILE, "文件传输", true, file_transfer_cb);
    make_cell(0, 2, LV_SYMBOL_BLUETOOTH, "蓝牙", false, NULL);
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
