/**
 * @file settings_display_ui.c
 * @brief 设置 → 界面：歌词页背景样式（选项卡切换）
 *
 * 三个选项做成一条分段选项卡（高斯模糊 / 黑色遮罩 / 无），点哪段选哪段，
 * 选中段高亮并立刻写 NVS（`ui/lbg`）；歌词页在下一个 100ms tick 发现样式
 * 变了就换背景图。点返回/下滑/右滑退出，回上一级菜单。
 */
#include "ui/settings_display_ui.h"

#include "core/ui/font_ttf.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/lyrics_style.h"
#include "esp_log.h"
#include "lvgl.h"
#include "ui/font_menu_30.h"
#include "ui/settings_ui.h"

static const char *TAG = "display_page";

/* ---- 布局（屏幕 460×460）---- */
#define SCR_W        460
#define SCR_H        460
#define HEAD_H       72
#define ROW_W        412 /* 选项卡总宽：两侧各留 24 */
#define SEG_COUNT    3
#define SEG_PAD      4   /* 外框内边距：选中块比外框小一圈 */
#define SEG_H        68
#define SEG_Y        (HEAD_H + 40)
#define LABEL_Y      (HEAD_H + 6) /* "歌词背景"小标题 */
#define HINT_Y       (SEG_Y + SEG_H + 24)

/* ---- 配色（与设置项一致）---- */
#define COLOR_BG      0x000000
#define COLOR_TRACK   0x1A1F27 /* 选项卡外框底色 */
#define COLOR_PILL    0x2F4A63 /* 选中块底色 */
#define COLOR_TEXT    0xF2F6FA
#define COLOR_DIM     0x6C7686
#define COLOR_ACCENT  0x4CC2FF

static lv_obj_t *s_scr;
static lv_obj_t *s_seg[SEG_COUNT];       /* 三个选中块（选中才显示底色） */
static lv_obj_t *s_seg_label[SEG_COUNT]; /* 段内文字 */
static lv_obj_t *s_hint;
static bool s_visible;
static bool s_from_list;

/** 第 index 段对应哪种样式 */
static lyrics_style_t seg_to_style(int index)
{
    switch (index) {
    case 1:
        return LYRICS_STYLE_SCRIM;
    case 2:
        return LYRICS_STYLE_NONE;
    case 0:
    default:
        return LYRICS_STYLE_BLUR;
    }
}

/** 每段对应的说明（底部随选择变化） */
static const char *seg_to_desc(lyrics_style_t style)
{
    switch (style) {
    case LYRICS_STYLE_SCRIM:
        return "封面压暗一半，几乎零开销，字最清楚";
    case LYRICS_STYLE_NONE:
        return "直接用封面原图，浅色封面上白字会发糊";
    case LYRICS_STYLE_BLUR:
    default:
        return "换封面时在后台算一次（约 190ms），出图前先垫压暗封面";
    }
}

/** 按当前样式刷新三段的底色/文字色与底部说明 */
static void update_tabs(void)
{
    const lyrics_style_t cur = lyrics_style_get();
    for (int i = 0; i < SEG_COUNT; i++) {
        const bool on = (seg_to_style(i) == cur);
        if (s_seg[i] != NULL) {
            lv_obj_set_style_bg_opa(s_seg[i], on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_color(s_seg[i], lv_color_hex(COLOR_PILL), 0);
        }
        if (s_seg_label[i] != NULL) {
            lv_obj_set_style_text_color(s_seg_label[i],
                                        lv_color_hex(on ? COLOR_TEXT : COLOR_DIM), 0);
        }
    }
    if (s_hint != NULL) {
        lv_label_set_text(s_hint, seg_to_desc(cur));
    }
}

static void seg_clicked_cb(lv_event_t *e)
{
    if (lvgl_port_touch_moved()) {
        return;
    }
    const int index = (int)(intptr_t)lv_event_get_user_data(e);
    lyrics_style_set(seg_to_style(index));
    update_tabs();
    ESP_LOGI(TAG, "选择歌词背景：%s", lyrics_style_name(seg_to_style(index)));
}

/** 建一个分段：每段等宽，内部一个圆角"选中块"+ 居中文字 */
static void make_seg(int index, const char *name)
{
    const int cell_w = (ROW_W - 2 * SEG_PAD) / SEG_COUNT;

    lv_obj_t *seg = lv_obj_create(s_scr);
    lv_obj_remove_style_all(seg);
    lv_obj_set_size(seg, cell_w, SEG_H - 2 * SEG_PAD);
    lv_obj_set_pos(seg, (SCR_W - ROW_W) / 2 + SEG_PAD + index * cell_w, SEG_Y + SEG_PAD);
    lv_obj_set_style_radius(seg, 14, 0);
    lv_obj_set_style_bg_color(seg, lv_color_hex(COLOR_PILL), 0);
    lv_obj_set_style_bg_opa(seg, LV_OPA_TRANSP, 0); /* 默认不亮，选中时由 update_tabs 点亮 */
    lv_obj_set_scrollable(seg, false);
    lv_obj_set_clickable(seg, true);
    lv_obj_add_event_cb(seg, seg_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)index);

    lv_obj_t *label = lv_label_create(seg);
    lv_label_set_text(label, name);
    lv_obj_set_style_text_font(label, &font_menu_30, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(COLOR_DIM), 0);
    lv_obj_center(label);

    s_seg[index] = seg;
    s_seg_label[index] = label;
}

static void back_clicked_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    settings_display_ui_hide();
}

/** 手势：下滑或右滑都回上一级菜单 */
static void page_swipe_cb(lv_dir_t dir)
{
    if (dir == LV_DIR_BOTTOM || dir == LV_DIR_RIGHT) {
        settings_display_ui_hide();
    }
}

void settings_display_ui_show(bool from_list)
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

    lv_obj_t *back = lv_label_create(s_scr);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 18, 20);
    lv_obj_set_clickable(back, true);
    lv_obj_set_ext_click_area(back, 20);
    lv_obj_add_event_cb(back, back_clicked_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = lv_label_create(s_scr);
    lv_label_set_text(title, "界面");
    lv_obj_set_style_text_font(title, &font_menu_30, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 18);

    /* ---- 小节标题 ---- */
    lv_obj_t *cap = lv_label_create(s_scr);
    lv_label_set_text(cap, "歌词背景");
    lv_obj_set_style_text_font(cap, &font_menu_30, 0);
    lv_obj_set_style_text_color(cap, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(cap, LV_ALIGN_TOP_MID, 0, LABEL_Y);

    /* ---- 选项卡外框（一段圆角深色底，里面三个等宽选中块）---- */
    lv_obj_t *track = lv_obj_create(s_scr);
    lv_obj_remove_style_all(track);
    lv_obj_set_size(track, ROW_W, SEG_H);
    lv_obj_align(track, LV_ALIGN_TOP_MID, 0, SEG_Y);
    lv_obj_set_style_bg_color(track, lv_color_hex(COLOR_TRACK), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(track, 18, 0);
    lv_obj_set_scrollable(track, false);
    lv_obj_set_clickable(track, false); /* 点到空隙别吃掉事件，交给下面的段 */

    make_seg(0, "高斯模糊");
    make_seg(1, "黑色遮罩");
    make_seg(2, "无");

    /* ---- 说明（随选择变）---- */
    s_hint = lv_label_create(s_scr);
    lv_label_set_text(s_hint, " ");
    lv_obj_set_style_text_font(s_hint, font_ttf_get() ? font_ttf_get() : &font_menu_30, 0);
    lv_obj_set_style_text_color(s_hint, lv_color_hex(COLOR_DIM), 0);
    lv_obj_set_style_text_align(s_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_hint, ROW_W);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(s_hint, LV_ALIGN_TOP_MID, 0, HINT_Y);

    update_tabs();
    lv_screen_load(s_scr);
    s_visible = true;
    ESP_LOGI(TAG, "界面设置页已打开（歌词背景：%s）", lyrics_style_name(lyrics_style_get()));
}

void settings_display_ui_hide(void)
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
    s_hint = NULL;
    for (int i = 0; i < SEG_COUNT; i++) {
        s_seg[i] = NULL;
        s_seg_label[i] = NULL;
    }

    settings_ui_show_from(s_from_list);
    ESP_LOGI(TAG, "界面设置页已关闭");
}

bool settings_display_ui_is_visible(void)
{
    return s_visible;
}
