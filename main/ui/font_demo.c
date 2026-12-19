/**
 * @file font_demo.c
 * @brief 用 SD 卡里的 .ttf（FreeType 光栅化）显示 24px 中英文的演示页
 */

#include "font_demo.h"

#include <stdio.h>

#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "font_demo";

#define DEMO_COLOR_BG    0x0B0E14
#define DEMO_COLOR_TEXT  0xE6EDF3
#define DEMO_COLOR_DIM   0x8B949E
#define DEMO_COLOR_ACCENT 0x4CC2FF

#define DEMO_FONT_PX CONFIG_FONT_TTF_SIZE

static lv_obj_t *s_demo_scr;
static lv_obj_t *s_tick_label;
static lv_timer_t *s_tick_timer;

/** 每秒把"已运行 N 秒"刷新一次，用来确认页面还在正常重绘 */
static void tick_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (s_tick_label == NULL) {
        return;
    }
    lv_label_set_text_fmt(s_tick_label, "%u s", (unsigned)(lv_tick_get() / 1000U));
}

void font_demo_show(const lv_font_t *font, const char *file_name)
{
    font_demo_destroy();

    s_demo_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_demo_scr, lv_color_hex(DEMO_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_demo_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(s_demo_scr, lv_color_hex(DEMO_COLOR_TEXT), 0);
    lv_obj_set_scrollable(s_demo_scr, false);
    lv_obj_set_style_border_width(s_demo_scr, 0, 0);
    lv_obj_set_style_pad_all(s_demo_scr, 0, 0);

    /* 标题用内建位图字体，和下面的 TTF 文字形成对照 */
    lv_obj_t *title = lv_label_create(s_demo_scr);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(DEMO_COLOR_ACCENT), 0);
    lv_label_set_text_fmt(title, "FreeType %d px", DEMO_FONT_PX);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 22);

    lv_obj_t *sub = lv_label_create(s_demo_scr);
    lv_obj_set_style_text_font(sub, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(DEMO_COLOR_DIM), 0);
    lv_label_set_text_fmt(sub, "SD 卡 / fonts / %s", file_name ? file_name : "?");
    lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, 60);

    if (font == NULL) {
        lv_obj_t *fail = lv_label_create(s_demo_scr);
        lv_obj_set_style_text_font(fail, &lv_font_montserrat_20, 0);
        lv_label_set_text(fail, "TTF font not loaded\n(check /sdcard/fonts)");
        lv_obj_align(fail, LV_ALIGN_CENTER, 0, 0);
        lv_screen_load(s_demo_scr);
        return;
    }

    /* 分隔线 */
    lv_obj_t *line = lv_obj_create(s_demo_scr);
    lv_obj_set_size(line, 380, 1);
    lv_obj_set_style_bg_color(line, lv_color_hex(0x30363D), 0);
    lv_obj_set_style_border_width(line, 0, 0);
    lv_obj_set_scrollable(line, false);
    lv_obj_align(line, LV_ALIGN_TOP_MID, 0, 88);

    /* 主内容：中英数混排，全部用 TTF 字体 */
    lv_obj_t *text = lv_label_create(s_demo_scr);
    lv_obj_set_style_text_font(text, font, 0);
    lv_obj_set_style_text_color(text, lv_color_hex(DEMO_COLOR_TEXT), 0);
    lv_obj_set_style_text_line_space(text, 6, 0);
    lv_obj_set_width(text, 400);
    lv_label_set_long_mode(text, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(text,
                      "汉字字形测试：\n"
                      "永和九年，岁在癸丑\n"
                      "春眠不觉晓，处处闻啼鸟\n"
                      "\n"
                      "FreeType 24px bitmap\n"
                      "ABCDEFGHIJKLM abcdefghijk\n"
                      "0123456789 !@#$%&*()[]");
    lv_obj_align(text, LV_ALIGN_TOP_MID, 0, 104);

    /* 底部：说明这行是 TTF 实时光栅化出来的，且页面仍在刷新 */
    s_tick_label = lv_label_create(s_demo_scr);
    lv_obj_set_style_text_font(s_tick_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_tick_label, lv_color_hex(DEMO_COLOR_DIM), 0);
    lv_label_set_text(s_tick_label, "0 s");
    lv_obj_align(s_tick_label, LV_ALIGN_BOTTOM_MID, 0, -18);

    s_tick_timer = lv_timer_create(tick_timer_cb, 1000, NULL);

    lv_screen_load(s_demo_scr);
    ESP_LOGI(TAG, "字体演示页已显示（%dpx，字库 %s）", DEMO_FONT_PX,
             file_name ? file_name : "?");
}

void font_demo_destroy(void)
{
    if (s_tick_timer != NULL) {
        lv_timer_delete(s_tick_timer);
        s_tick_timer = NULL;
    }
    if (s_demo_scr != NULL) {
        lv_obj_delete(s_demo_scr);
        s_demo_scr = NULL;
        s_tick_label = NULL;
    }
}
