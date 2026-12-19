/**
 * @file scan_ui.c
 * @brief 音乐扫描页：一个大按钮（扫描 music 目录 + 建播放列表）+ 一个开关（扫描时转码封面）
 *
 * 视觉与设置页一致：纯黑底、深灰圆角卡片、青色强调色。
 * 结果与进度就地显示在底部状态行（不弹全屏提示）。
 *
 * "转码封面"= 把内嵌封面（本来就是 JPEG）原样导出到 <music>/.cover/<序号>.jpg，
 * 见 core/music/cover_extract.c。开关状态存 NVS（audio / scan_cover）。
 */
#include "ui/scan_ui.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "core/music/cover_extract.h"
#include "core/music/music_player.h"
#include "core/ui/font_ttf.h"
#include "core/ui/lvgl_port.h"
#include "esp_log.h"
#include "lvgl.h"
#include "nvs.h"
#include "ui/font_menu_30.h"
#include "ui/menu_list_ui.h"
#include "ui/settings_ui.h"
#include "ui/list_ui.h"

static const char *TAG = "scan_ui";

/* ---- 布局 ---- */
#define SCR_W           460
#define SCR_H           460
#define HEAD_H          72
#define CARD_W          412
#define BTN_H           104
#define BTN_Y           (HEAD_H + 10)          /* = 82 */
#define SW_ROW_H        88
#define SW_ROW_Y        (BTN_Y + BTN_H + 20)   /* = 206 */
#define STATUS_Y        320
#define DETAIL_Y        336
#define ROW_RADIUS      18

/* ---- 配色 ---- */
#define COLOR_BG        0x000000
#define COLOR_CARD      0x263041
#define COLOR_TEXT      0xF2F6FA
#define COLOR_DIM       0x6C7686
#define COLOR_ACCENT    0x4CC2FF

/* 封面缓存目录与播放列表 */
#define SCAN_COVER_DIR  CONFIG_MUSIC_DIR "/.cover"
#define SCAN_COVER_EXT  ".raw"
/* 预渲染文件放在每个曲目目录下的 .cover/ 里（与 cover_art 的查找路径一致） */
#define SCAN_COVER_SUBDIR "/.cover"
#define SCAN_PLAYLIST   CONFIG_MUSIC_DIR "/playlist.txt"

/* NVS：开关状态 */
#define SCAN_NVS_NS     "audio"
#define SCAN_NVS_KEY    "scan_cover"

static lv_obj_t *s_scr;
static lv_obj_t *s_status;
static lv_obj_t *s_detail;
static lv_obj_t *s_switch;
static bool s_visible;
static bool s_from_list;   /* true = 从"左滑菜单 → 设置"进来：退出直接回左滑菜单页 */

static bool load_cover_switch(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(SCAN_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        (void)nvs_get_u8(h, SCAN_NVS_KEY, &v);
        nvs_close(h);
    }
    return v != 0;
}

static void save_cover_switch(bool on)
{
    nvs_handle_t h;
    if (nvs_open(SCAN_NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    (void)nvs_set_u8(h, SCAN_NVS_KEY, on ? 1 : 0);
    (void)nvs_commit(h);
    nvs_close(h);
}

static void set_status(const char *text)
{
    if (s_status != NULL) {
        lv_label_set_text(s_status, text);
        lv_obj_set_style_text_color(s_status, lv_color_hex(COLOR_ACCENT), 0);
    }
}

/**
 * @brief 说明行用的字体：必须是含中文的字体
 *
 * 这里原来是 Montserrat 16，只有拉丁字母，中文全渲染成方框。
 * 回退顺序与列表页一致：卡上 TTF → Montserrat（实在没有就认了）。
 */
static const lv_font_t *hint_font(void)
{
    const lv_font_t *f = font_ttf_get();
    if (f != NULL) {
        return f;
    }
    return &lv_font_montserrat_16;
}

static void set_detail(const char *text)
{
    if (s_detail != NULL) {
        lv_obj_set_style_text_font(s_detail, hint_font(), 0);
        lv_label_set_text(s_detail, text);
        lv_obj_set_style_text_color(s_detail, lv_color_hex(COLOR_DIM), 0);
    }
}

/** 开关事件：记住选择 */
static void cover_switch_cb(lv_event_t *e)
{
    (void)e;
    bool on = lv_obj_has_state(s_switch, LV_STATE_CHECKED);
    save_cover_switch(on);
    ESP_LOGI(TAG, "扫描时转码封面：%s", on ? "开" : "关");
    set_detail(on ? "将在扫描时预渲染封面（460x460 RGB565）到 music/.cover" : "只建播放列表，不处理封面");
}

/**
 * @brief 扫一遍曲库：建播放列表；开关打开时顺带预渲染封面
 */
static void do_scan(void)
{
    const bool export_cover = lv_obj_has_state(s_switch, LV_STATE_CHECKED);

    set_status("扫描中…");
    set_detail(export_cover ? "正在预渲染封面，比较慢，请稍候" : "正在扫描 music 目录");
    lv_refr_now(NULL); /* 先把提示刷出去，再阻塞扫盘 */

    /* 0) 扫描要读 SD，可能还要解 JPEG 预渲染封面，与播放抢 PSRAM 与内部 DMA
     *    内存。正在播就先停掉，把解码器/任务栈/DMA 全还回去，扫完再起播。 */
    const int resume_idx = music_player_scan_enter();

    /* 1) 重扫曲库（重建曲目表/目录表） */
    list_ui_invalidate();
    esp_err_t scan_result = music_player_rescan();
    const int count = music_player_track_count();

    /* 2) 写播放列表 */
    bool exported = scan_result == ESP_OK && music_player_write_playlist(SCAN_PLAYLIST) == ESP_OK;
    if (exported) {
        ESP_LOGI(TAG, "播放列表：%s", SCAN_PLAYLIST);
    }

    /* 3) 可选：导出内嵌封面 */
    int covers = 0;
    if (export_cover && count > 0) {
        if (mkdir(SCAN_COVER_DIR, 0777) != 0) {
            /* 已存在时会失败，不算错 */
            ESP_LOGD(TAG, "%s 已存在或创建失败", SCAN_COVER_DIR);
        }
        for (int i = 0; i < count; i++) {
            char path[192];
            if (music_player_build_path(i, path, sizeof(path)) != ESP_OK) {
                continue;
            }
            /* 预渲染文件跟曲目放同一个目录下的 .cover/：cover_art 就是按这个路径找的 */
            const char *base = strrchr(path, '/');
            if (base == NULL) {
                continue;
            }
            const size_t dlen = (size_t)(base - path);
            base += 1;
            char dir[200];
            snprintf(dir, sizeof(dir), "%.*s" SCAN_COVER_SUBDIR, (int)dlen, path);
            if (mkdir(dir, 0777) != 0) {
                /* 已存在时会失败，不算错 */
                ESP_LOGD(TAG, "%s 已存在或创建失败", dir);
            }
            char name[136];
            snprintf(name, sizeof(name), "%.120s%s", base, SCAN_COVER_EXT);
            char out[340];
            snprintf(out, sizeof(out), "%s/%s", dir, name);
            char msg[96];
            snprintf(msg, sizeof(msg), "预渲染封面 %d/%d…", i + 1, count);
            set_status(msg);
            lv_refr_now(NULL);

            if (cover_render_raw(path, out) == ESP_OK) {
                covers++;
            } else {
                remove(out); /* 没提到图就把空文件清掉 */
            }
        }
    }

    char buf[96];
    snprintf(buf, sizeof(buf), scan_result == ESP_OK ? "扫描完成：%d 首" : "仅载入 %d 首", count);
    set_status(buf);
    char d[192];
    if (!exported) {
        snprintf(d, sizeof(d), "%s", scan_result == ESP_OK ? "播放列表写入失败" : "曲库未完整载入，请检查容量和路径长度");
    } else if (export_cover) {
        snprintf(d, sizeof(d), "已预渲染封面 %d 张 → 各目录/.cover\n播放列表 → music/playlist.txt",
                 covers);
    } else {
        snprintf(d, sizeof(d), "播放列表 → music/playlist.txt");
    }
    if (resume_idx >= 0) {
        /* 提示里说明播放会自己回来，免得用户以为扫描把播放搞停了 */
        const size_t used = strlen(d);
        if (used + sizeof("\n（扫描结束后继续播放）") <= sizeof(d)) {
            strcat(d, "\n（扫描结束后继续播放）");
        }
    }
    set_detail(d);
    ESP_LOGI(TAG, "扫描完成：%d 首，预渲染封面 %d 张", count, covers);

    /* 起播走命令队列，不会在这里阻塞，提示文字已经刷进缓冲了 */
    music_player_scan_leave(resume_idx);
}

static void scan_button_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return; /* 是滑动不是点击 */
    }
    do_scan();
}

/** 手势：下滑或右滑回设置页 */
static void page_swipe_cb(lv_dir_t dir)
{
    if (dir == LV_DIR_BOTTOM || dir == LV_DIR_RIGHT) {
        scan_ui_hide();
    }
}

static void back_clicked_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    scan_ui_hide();
}

void scan_ui_show(void)
{
    scan_ui_show_from(true); /* 现在只从左滑菜单进来，退出也回那儿 */
}

void scan_ui_show_from(bool from_list)
{
    if (s_visible) {
        return;
    }
    s_from_list = from_list;

    s_scr = lv_obj_create(NULL);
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
    lv_label_set_text(title, "音乐扫描");
    lv_obj_set_style_text_font(title, &font_menu_30, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 18);

    /* 大按钮：开始扫描 */
    lv_obj_t *btn = lv_obj_create(s_scr);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, CARD_W, BTN_H);
    lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, BTN_Y);
    lv_obj_set_style_bg_color(btn, lv_color_hex(COLOR_CARD), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(btn, ROW_RADIUS, 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_set_style_border_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(btn, false);
    lv_obj_set_clickable(btn, true);
    lv_obj_add_event_cb(btn, scan_button_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *btn_label = lv_label_create(btn);
    lv_label_set_text(btn_label, "扫描音乐");
    lv_obj_set_style_text_font(btn_label, &font_menu_30, 0);
    lv_obj_set_style_text_color(btn_label, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_center(btn_label);

    /* 开关行：扫描时转码封面 */
    lv_obj_t *row = lv_obj_create(s_scr);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, CARD_W, SW_ROW_H);
    lv_obj_align(row, LV_ALIGN_TOP_MID, 0, SW_ROW_Y);
    lv_obj_set_style_bg_color(row, lv_color_hex(COLOR_CARD), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, ROW_RADIUS, 0);
    lv_obj_set_scrollable(row, false);
    lv_obj_set_clickable(row, false); /* 只让开关本身响应，避免误点 */

    lv_obj_t *row_label = lv_label_create(row);
    lv_label_set_text(row_label, "扫描时转码封面");
    lv_obj_set_style_text_font(row_label, &font_menu_30, 0);
    lv_obj_set_style_text_color(row_label, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(row_label, LV_ALIGN_LEFT_MID, 28, 0);

    s_switch = lv_switch_create(row);
    lv_obj_align(s_switch, LV_ALIGN_RIGHT_MID, -28, 0);
    lv_obj_set_size(s_switch, 64, 32);
    lv_obj_set_style_bg_color(s_switch, lv_color_hex(0x3A4356), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_switch, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
    if (load_cover_switch()) {
        lv_obj_add_state(s_switch, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(s_switch, cover_switch_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* 状态行 + 说明行 */
    s_status = lv_label_create(s_scr);
    lv_label_set_text(s_status, "点上面的按钮开始扫描");
    lv_obj_set_style_text_font(s_status, &font_menu_30, 0);
    lv_obj_set_style_text_color(s_status, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, STATUS_Y);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(s_status, CARD_W);

    s_detail = lv_label_create(s_scr);
    lv_label_set_text(s_detail, "扫描 music 目录并创建 music/playlist.txt");
    lv_obj_set_style_text_font(s_detail, hint_font(), 0);
    lv_obj_set_style_text_color(s_detail, lv_color_hex(COLOR_DIM), 0);
    lv_obj_align(s_detail, LV_ALIGN_TOP_MID, 0, DETAIL_Y);
    lv_label_set_long_mode(s_detail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(s_detail, CARD_W);

    lv_screen_load(s_scr);
    s_visible = true;
    ESP_LOGI(TAG, "音乐扫描页已打开（转码封面开关：%s，入口：%s）",
             load_cover_switch() ? "开" : "关", s_from_list ? "左滑菜单" : "上滑菜单");
}

void scan_ui_hide(void)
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
    s_status = NULL;
    s_detail = NULL;
    s_switch = NULL;
    /* 各回各家：从"左滑菜单 → 设置"进来的，直接回左滑菜单页；
       从"上滑网格 → 设置"进来的，原路回设置页（设置页自己记着再往哪儿退）。 */
    if (s_from_list) {
        menu_list_ui_show();
    } else {
        settings_ui_show_from(false);
    }
    ESP_LOGI(TAG, "音乐扫描页已关闭（%s）", s_from_list ? "回左滑菜单" : "原路回设置页");
}

bool scan_ui_is_visible(void)
{
    return s_visible;
}

void scan_ui_test_scan(void)
{
    /* 自测：把开关临时打开，让 do_scan 真的去预渲染封面 */
    if (s_switch != NULL) {
        lv_obj_add_state(s_switch, LV_STATE_CHECKED);
    }
    do_scan();
}
