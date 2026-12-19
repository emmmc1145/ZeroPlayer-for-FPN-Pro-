/**
 * @file app_ui.c
 * @brief 基础显示验证界面
 *
 * 界面元素各有明确的"验证目的"：
 *   标题/副标题 → 字体与字形渲染
 *   呼吸圆环   → 矢量绘制管线 + 动画 + 定时器刷新
 *   R/G/B 色块 → RGB565 字节序是否正确（红蓝互换说明 rgb_ele_order 弄错了）
 *   运行秒数   → LVGL 任务与 lv_timer 是否在正常节拍上
 */
#include "ui/app_ui.h"

#include "lvgl.h"

/* 配色（深色底，避免 AMOLED 大面积高亮，也便于看边缘是否漏像素） */
#define COLOR_BG       0x0B0E14
#define COLOR_TEXT_DIM 0x8A93A6
#define COLOR_TEXT     0xE6EAF2
#define COLOR_ACCENT   0x4CC2FF
#define COLOR_ARC_BG   0x1E2430
#define COLOR_ARC_FG   0x37C6A4

static lv_obj_t *s_uptime_label;
static lv_obj_t *s_sd_label;

/* 圆环动画每帧回调：直接把动画值写进 arc */
static void arc_anim_cb(void *var, int32_t value)
{
    lv_arc_set_value((lv_obj_t *)var, value);
}

/* 每秒刷新一次"运行秒数"，用来确认 LVGL 定时器在跑 */
static void uptime_timer_cb(lv_timer_t *timer)
{
    lv_obj_t *label = lv_timer_get_user_data(timer);
    lv_label_set_text_fmt(label, "已运行 %u 秒", (unsigned)(lv_tick_get() / 1000));
}

/* 建一个带字母的色块，用于检查 RGB 顺序 */
static void create_color_block(lv_obj_t *parent, lv_color_t color, const char *letter, int x_ofs)
{
    lv_obj_t *block = lv_obj_create(parent);
    lv_obj_remove_style_all(block);
    lv_obj_set_size(block, 60, 34);
    lv_obj_set_style_bg_color(block, color, 0);
    lv_obj_set_style_bg_opa(block, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(block, 8, 0);
    lv_obj_align(block, LV_ALIGN_BOTTOM_MID, x_ofs, -18);
    /* 色块只是视觉元素，不允许滚动/点击（9.x 风格 setter，由 lvgl_compat.h 映射到 8.4） */
    lv_obj_set_scrollable(block, false);
    lv_obj_set_clickable(block, false);

    lv_obj_t *letter_label = lv_label_create(block);
    lv_label_set_text(letter_label, letter);
    lv_obj_set_style_text_color(letter_label, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_text_font(letter_label, &lv_font_montserrat_20, 0);
    lv_obj_center(letter_label);
}

void app_ui_create(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_scrollable(scr, false);
    lv_obj_set_style_bg_color(scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    /* ---------- 顶部：设备与库版本 ---------- */
    lv_obj_t *board_label = lv_label_create(scr);
    lv_label_set_text(board_label, "ESP32-S31");
    lv_obj_set_style_text_font(board_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(board_label, lv_color_hex(COLOR_TEXT_DIM), 0);
    lv_obj_align(board_label, LV_ALIGN_TOP_LEFT, 20, 18);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "LVGL 8.4.0");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 20, 48);

    lv_obj_t *subtitle = lv_label_create(scr);
    lv_label_set_text(subtitle, "CO5300 · QSPI 40MHz · 460x460");
    lv_obj_set_style_text_font(subtitle, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(subtitle, lv_color_hex(COLOR_TEXT_DIM), 0);
    lv_obj_align(subtitle, LV_ALIGN_TOP_LEFT, 20, 92);

    /* ---------- 右上角：SD 卡状态（挂载结果由 main.c 在初始化后回填）---------- */
    s_sd_label = lv_label_create(scr);
    lv_label_set_text(s_sd_label, "SD: 检测中…");
    lv_obj_set_style_text_font(s_sd_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_sd_label, lv_color_hex(COLOR_TEXT_DIM), 0);
    lv_obj_set_style_text_align(s_sd_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(s_sd_label, LV_ALIGN_TOP_RIGHT, -20, 18);

    /* ---------- 中间：呼吸圆环（矢量绘制 + 动画）---------- */
    lv_obj_t *arc = lv_arc_create(scr);
    lv_obj_set_size(arc, 176, 176);
    lv_obj_align(arc, LV_ALIGN_CENTER, 0, 16);
    lv_obj_set_clickable(arc, false);
    lv_obj_set_style_arc_width(arc, 14, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, lv_color_hex(COLOR_ARC_BG), LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 14, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, lv_color_hex(COLOR_ARC_FG), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    /* 拖拽用的旋钮去掉：这是纯展示用的环 */
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(arc, 0, LV_PART_KNOB);

    lv_arc_set_rotation(arc, 270);         /* 从 12 点方向开始画 */
    lv_arc_set_bg_angles(arc, 0, 360);     /* 背景圆环整圈 */
    lv_arc_set_range(arc, 0, 100);
    lv_arc_set_value(arc, 0);

    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, arc);
    lv_anim_set_values(&anim, 0, 100);
    lv_anim_set_duration(&anim, 1600);
    lv_anim_set_playback_duration(&anim, 1600);
    lv_anim_set_repeat_delay(&anim, 300);
    lv_anim_set_repeat_count(&anim, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&anim, arc_anim_cb);
    lv_anim_start(&anim);

    lv_obj_t *arc_label = lv_label_create(arc);
    lv_label_set_text(arc_label, "S31");
    lv_obj_set_style_text_font(arc_label, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(arc_label, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_center(arc_label);

    /* ---------- 底部：RGB 顺序自检 + 运行时间 ---------- */
    create_color_block(scr, lv_color_hex(0xFF4D4D), "R", -72);
    create_color_block(scr, lv_color_hex(0x4DFF88), "G", 0);
    create_color_block(scr, lv_color_hex(0x4D8CFF), "B", 72);

    s_uptime_label = lv_label_create(scr);
    lv_label_set_text(s_uptime_label, "已运行 0 秒");
    lv_obj_set_style_text_font(s_uptime_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_uptime_label, lv_color_hex(COLOR_TEXT_DIM), 0);
    lv_obj_align(s_uptime_label, LV_ALIGN_BOTTOM_MID, 0, -68);

    /* 在 LVGL 任务里创建 → 回调也在 LVGL 任务里执行，无需额外加锁 */
    lv_timer_create(uptime_timer_cb, 1000, s_uptime_label);
}

void app_ui_set_sd_info(const char *text)
{
    if (s_sd_label == NULL) {
        return;
    }
    if (text == NULL) {
        text = "";
    }
    lv_label_set_text(s_sd_label, text);
}
