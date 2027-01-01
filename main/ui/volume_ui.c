/**
 * 侧边音量条
 *
 * 设计参考手机：右侧浮出一个胶囊面板，图标 + 竖向轨道 + 百分比，1.6 秒后淡出。
 * 放在 lv_layer_top() 上，与当前屏幕无关；只在按键改音量时出现，平时不占视线。
 */
#include "ui/music_palette.h"
#include "ui/volume_ui.h"

#include "esp_log.h"

static const char *TAG = "volume_ui";

/* ---- 配色（与播放器界面同一套）---- */
#define COLOR_PANEL_BG   UI_THEME(0x141A24, MUSIC_SURFACE)
#define COLOR_PANEL_BD   UI_THEME(0x2A3342, MUSIC_LINE)
#define COLOR_TRACK      UI_THEME(0x2A3342, MUSIC_LINE)
#define COLOR_FILL       UI_THEME(0x4CC2FF, MUSIC_PRIMARY)
#define COLOR_TEXT       UI_THEME(0xE6EDF3, MUSIC_WHITE)

/* ---- 尺寸：460×460 屏，右侧留 14px 边距 ---- */
#define PANEL_W          62
#define PANEL_H          268
#define PANEL_RIGHT_X    (-14)
#define TRACK_W          8
#define TRACK_TOP_Y      52      /* 距面板顶部：留出图标位 */
#define TRACK_BOTTOM_PAD 46      /* 距面板底部：留出百分比标签位 */

#define HIDE_DELAY_MS    1600    /* 最后一次按键后多久开始淡出 */
#define FADE_MS          260
#define TICK_MS          100     /* 判断"是否该淡出"的轮询周期 */

static lv_obj_t *s_panel = NULL;
static lv_obj_t *s_fill = NULL;
static lv_obj_t *s_pct = NULL;
static lv_obj_t *s_icon = NULL;
static lv_timer_t *s_tick_timer = NULL;

static int32_t s_track_h = 0;      /* 轨道总高度，建面板时算一次 */
static uint32_t s_deadline = 0;    /* 到这个 tick 开始淡出 */
static bool s_fading = false;

static void fade_exec_cb(void *var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void fade_done_cb(lv_anim_t *a)
{
    (void)a;
    s_fading = false;
    if (s_panel != NULL) {
        lv_obj_set_hidden(s_panel, true);
    }
}

static void (*s_hide_cb)(void);   /* 收起时通知外面（用来存音量） */

void volume_ui_set_hide_cb(void (*cb)(void))
{
    s_hide_cb = cb;
}

static void start_fade_out(void)
{
    if (s_fading || s_panel == NULL) {
        return;
    }
    s_fading = true;

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_panel);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_time(&a, FADE_MS);
    lv_anim_set_exec_cb(&a, fade_exec_cb);
    lv_anim_set_completed_cb(&a, fade_done_cb);
    lv_anim_start(&a);

    /* 收起这一刻把音量落盘：用户调完停手、条子消失 = 一次完整的调节结束。
       放在这里而不是每次按键都写，是为了不把 flash 写穿（一次 nvs_commit 几毫秒）。 */
    if (s_hide_cb != NULL) {
        s_hide_cb();
    }
}

static void tick_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (s_panel == NULL || s_fading) {
        return;
    }
    /* 面板本来就是隐藏的就不用管 */
    if (lv_obj_is_hidden(s_panel)) {
        return;
    }
    if ((int32_t)(lv_tick_get() - s_deadline) >= 0) {
        start_fade_out();
    }
}

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_color(l, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    return l;
}

static void volume_ui_build(void)
{
    lv_obj_t *top = lv_layer_top();

    /* 面板：胶囊形，半透明深色 */
    s_panel = lv_obj_create(top);
    lv_obj_set_size(s_panel, PANEL_W, PANEL_H);
    lv_obj_align(s_panel, LV_ALIGN_RIGHT_MID, PANEL_RIGHT_X, 0);
    lv_obj_set_style_bg_color(s_panel, lv_color_hex(COLOR_PANEL_BG), 0);
    lv_obj_set_style_bg_opa(s_panel, LV_OPA_90, 0);
    lv_obj_set_style_border_color(s_panel, lv_color_hex(COLOR_PANEL_BD), 0);
    lv_obj_set_style_border_width(s_panel, 1, 0);
    lv_obj_set_style_radius(s_panel, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(s_panel, 0, 0);
    lv_obj_set_style_shadow_width(s_panel, 18, 0);
    lv_obj_set_style_shadow_opa(s_panel, LV_OPA_40, 0);
    /* 只做显示，不抢触摸：否则它弹出来时会吃掉底下按钮的点击 */
    lv_obj_set_clickable(s_panel, false);
    lv_obj_set_scrollable(s_panel, false);

    /* 图标：音量最大 / 静音 两种 */
    s_icon = make_label(s_panel, &lv_font_montserrat_16);
    lv_label_set_text(s_icon, LV_SYMBOL_VOLUME_MAX);
    lv_obj_align(s_icon, LV_ALIGN_TOP_MID, 0, 18);

    /* 竖向轨道 */
    s_track_h = PANEL_H - TRACK_TOP_Y - TRACK_BOTTOM_PAD;
    lv_obj_t *track = lv_obj_create(s_panel);
    lv_obj_set_size(track, TRACK_W, s_track_h);
    lv_obj_align(track, LV_ALIGN_TOP_MID, 0, TRACK_TOP_Y);
    lv_obj_set_style_bg_color(track, lv_color_hex(COLOR_TRACK), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(track, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(track, 0, 0);
    lv_obj_set_style_pad_all(track, 0, 0);
    lv_obj_set_clickable(track, false);
    lv_obj_set_scrollable(track, false);

    /* 已选音量：贴着轨道底部往上长 */
    s_fill = lv_obj_create(track);
    lv_obj_set_size(s_fill, TRACK_W, 1);
    lv_obj_align(s_fill, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(s_fill, lv_color_hex(COLOR_FILL), 0);
    lv_obj_set_style_bg_opa(s_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_fill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_fill, 0, 0);
    lv_obj_set_style_pad_all(s_fill, 0, 0);
    lv_obj_set_clickable(s_fill, false);

    /* 百分比 */
    s_pct = make_label(s_panel, &lv_font_montserrat_14);
    lv_label_set_text(s_pct, "0");
    lv_obj_align(s_pct, LV_ALIGN_BOTTOM_MID, 0, -16);

    /* 常驻 tick：只判断"到点了没有"，比每次 show 重建定时器稳 */
    s_tick_timer = lv_timer_create(tick_timer_cb, TICK_MS, NULL);

    lv_obj_set_hidden(s_panel, true);
    lv_obj_set_style_opa(s_panel, LV_OPA_TRANSP, 0);

    ESP_LOGI(TAG, "音量面板已创建（%dx%d，右侧 %d）", PANEL_W, PANEL_H, PANEL_RIGHT_X);
}

void volume_ui_show(int level)
{
    if (level < 0) {
        level = 0;
    }
    if (level > 100) {
        level = 100;
    }

    if (s_panel == NULL) {
        volume_ui_build();
        if (s_panel == NULL) {
            return;
        }
    }

    /* 数字与填充条 */
    char buf[8];
    lv_snprintf(buf, sizeof(buf), "%d", level);
    lv_label_set_text(s_pct, buf);

    int32_t h = (s_track_h * level) / 100;
    if (h < 2) {
        h = 2;              /* 0% 时也留一小截，表示"条还在，只是最小" */
    }
    lv_obj_set_height(s_fill, h);

    lv_label_set_text(s_icon, level == 0 ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX);

    /* 打断正在进行的淡出，直接拉回满不透明 */
    lv_anim_delete(s_panel, fade_exec_cb);
    s_fading = false;

    lv_obj_set_hidden(s_panel, false);
    lv_obj_set_style_opa(s_panel, LV_OPA_COVER, 0);

    /* 重新计时 */
    s_deadline = lv_tick_get() + HIDE_DELAY_MS;
}

void volume_ui_destroy(void)
{
    if (s_tick_timer != NULL) {
        lv_timer_delete(s_tick_timer);
        s_tick_timer = NULL;
    }
    if (s_panel != NULL) {
        lv_anim_delete(s_panel, fade_exec_cb);
        lv_obj_delete(s_panel);
        s_panel = NULL;
        s_fill = NULL;
        s_pct = NULL;
        s_icon = NULL;
        s_fading = false;
    }
}
