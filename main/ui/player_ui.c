/**
 * @file player_ui.c
 * @brief 播放器主界面（还原设计稿：深色底 + 上一首/播放/下一首 + 时间 + 进度条 + 循环/菜单）
 *
 * 布局全部按 460x460 画布硬算，数值集中在本文件的 LAYOUT 常量里，
 * 换分辨率只改这些常量即可。
 *
 * 图标用的是 LVGL 内置 Montserrat 里的符号字形（FontAwesome），
 * 与设计稿的形状一致：
 *   LV_SYMBOL_PREV        = 上一首（竖条 + 三角）
 *   LV_SYMBOL_NEXT        = 下一首
 *   LV_SYMBOL_PLAY/PAUSE  = 播放/暂停三角
 *   LV_SYMBOL_LOOP        = 循环（环形箭头）
 *   LV_SYMBOL_BARS        = 本地播放菜单
 */
#include "ui/quick_panel.h"
#include "ui/player_ui.h"

#include "core/ui/font_ttf.h"
#include "core/music/music_player.h"
#include "lvgl.h"
#include "core/ui/lvgl_port.h"
#include "ui/list_ui.h"
#include "ui/menu_ui.h"
#include "ui/menu_list_ui.h"
#include "ui/lyrics_ui.h"
#include "ui/local_eq_ui.h"
#include "ui/online_ui.h"
#include "ui/press_feedback.h"
#include "esp_cache.h"
#include "esp_memory_utils.h"

/* ---------------- 配色 ---------------- */
#include "ui/music_palette.h"
#include "ui/turntable.h"
#define COLOR_BG      MUSIC_BG
#define COLOR_ICON    UI_THEME(0xF7F9FC, MUSIC_WHITE)
#define COLOR_TEXT    UI_THEME(0xDCE2EE, MUSIC_WHITE) /* 时间文字 */
/* 提示条（解码失败等）：深一档的卡片色，和背景拉开但不出戏 */
#define COLOR_TOAST_BG   UI_THEME(0x1E2633, MUSIC_HIGH)
#define COLOR_TOAST_BD   UI_THEME(0x44506A, MUSIC_LINE)
#define COLOR_TOAST_TEXT UI_THEME(0xF2F6FF, MUSIC_WHITE)
/* 进度条真正表达的是"已播放 / 未播放"两段：底色是还没走到的那一段，
   必须是中性灰（深色背景上像一条空缺轨道），亮色只留给已播放部分。 */
#define COLOR_BAR_BG  UI_THEME(0x465461, MUSIC_LINE)
#define COLOR_BAR_FG  MUSIC_PRIMARY
/* 顶部曲目信息：歌名纯白，副行（格式/采样率/位深）压到浅灰，别和歌名抢注意力 */
#define COLOR_TITLE   UI_THEME(0xFFFFFF, MUSIC_WHITE)
#define COLOR_META    UI_THEME(0xC2CAD6, MUSIC_MUTED) /* 演唱者：比歌名暗一点，但在任何封面上都读得清 */
#define COLOR_META_DIM UI_THEME(0x99A3B2, MUSIC_MUTED)
#define COLOR_ORDER_ON MUSIC_PRIMARY /* 播放顺序图标的"已开启"色（单曲/随机） */

#define FADE_MS       130
#define UI_ANIM_SELFTEST 0 /* 临时：自动开关控制层测帧时间，验完改 0 */

/* ---------------- 布局（460x460） ---------------- */
#define SCR_W         460
#define SCR_H         460
#define ROW_MAIN_Y    228  /* 上一首/播放/下一首 这一排的垂直中心 */
#define X_PREV        74   /* 上一首图标中心 X */
#define X_NEXT        386  /* 下一首图标中心 X */
#define ROW_TIME_Y    318  /* 时间文字中心 Y */
#define X_EDGE        24   /* 左右安全边 */
#define BAR_Y         348  /* 进度条中心 Y */
#define BAR_H         UI_THEME(6, 12)
#define BAR_EXPANDED_H UI_THEME(20, 16)
#define BAR_W         (SCR_W - X_EDGE * 2)
#define ROW_BOTTOM_Y  424  /* 循环/菜单图标中心 Y */
#define TITLE_Y       26   /* 歌名标签上边距 */
#define TITLE_H       38   /* 歌名标签固定高度：超长歌名必须被裁成一行，否则会压到下面的副行 */
#define META_Y        70   /* 演唱者行上边距：紧贴 28px 歌名下方一行 */
#define META_H        32   /* 演唱者/文件信息行固定高度：只占一行，长文本用省略号 */
#define INFO_Y        104  /* 文件信息行（格式 | 采样率 | 位深）上边距：再下一行，两者都留一行高 */
#define ICON_SMALL    32   /* 循环、菜单字号 */
#define ICON_MAIN     40   /* 上一首、下一首、播放字号 */

static lv_obj_t *s_scr;

/** 滑动出来的 CLICKED 要丢掉：判定统一交给 lvgl_port 的手势轮询
 *  （20ms 采一次坐标，PRESSED/RELEASED 事件在拖动时坐标不更新，靠不住）
 */
static bool swipe_consumed(void)
{
    return lvgl_port_touch_moved();
}
static lv_obj_t *s_ui;           /* 所有控制件的容器：点背景空白处可整体淡出/淡入 */
static lv_obj_t *s_cover;

static lv_obj_t *s_title;        /* 顶部歌名（白） */
static lv_obj_t *s_meta;         /* 歌名下方第一行：演唱者（浅灰） */
static lv_obj_t *s_info;         /* 歌名下方第二行：格式 | 采样率 | 位深（更暗一点） */
static lv_obj_t *s_menu_icon;
static lv_obj_t *s_order_icon;   /* 左下角播放顺序图标（可点：顺序/单曲/随机） */
static lv_obj_t *s_order_badge;  /* 单曲循环时显示的小"1" */
static int      s_order;         /* 0 顺序 / 1 单曲 / 2 随机（与 music_order_t 对齐） */
static lv_obj_t *s_toast;        /* 顶部提示条（解码失败等），默认隐藏 */
static lv_obj_t *s_toast_label;
static lv_timer_t *s_toast_timer; /* 提示条自动消失的定时器 */
static lv_obj_t *s_bar;
static lv_obj_t *s_bar_fill;
static lv_obj_t *s_knob;
static uint32_t s_seek_session;
static int32_t s_seek_duration;
static int32_t s_seek_target;
static lv_coord_t s_press_x;
static bool s_dragging;
static lv_obj_t *s_time_cur;
static lv_obj_t *s_time_total;
static lv_obj_t *s_play_sym;
static lv_obj_t *s_skip[2];
static bool s_playing;
static bool s_ui_visible = true;  /* 控制界面是否可见（点背景切换） */
static lv_anim_t s_ui_anim;
static player_ui_action_cb_t s_action_cb;

/**
 * 在 (cx, cy) 处放一个纯图标标签。
 * 用 align+offset 定位而不是 x/y：LVGL 会按字形包围盒居中，改字号不用重算坐标。
 */
static lv_obj_t *create_icon(lv_obj_t *parent, const char *symbol, const lv_font_t *font,
                             uint32_t color, int32_t cx, int32_t cy)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_remove_style_all(label);
    lv_label_set_text(label, symbol);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    /* 符号字形的基线与方块不同心，往下压 2px 视觉上才居中 */
    lv_obj_align(label, LV_ALIGN_CENTER, cx - SCR_W / 2, cy - SCR_H / 2 + 2);
    return label;
}

static lv_obj_t *create_play_button(lv_obj_t *parent, int32_t cx, int32_t cy)
{
    lv_obj_t *ring = lv_obj_create(parent);
    lv_obj_remove_style_all(ring);
    lv_obj_set_scrollable(ring, false);
    lv_obj_set_style_pad_all(ring, 0, 0);
    lv_obj_align(ring, LV_ALIGN_CENTER, cx - SCR_W / 2, cy - SCR_H / 2);

    /* 按钮本体可点（继承 ring 的尺寸），点一下切换播放/暂停图标 */
    lv_obj_set_clickable(ring, true);
    return ring;
}

static void bar_height(void *obj, int32_t height)
{
    lv_obj_set_height(obj, height);
    lv_obj_set_height(s_bar_fill, height);
}

static void bar_resize(bool expanded)
{
    lv_anim_t animation;
    lv_anim_init(&animation);
    lv_anim_set_var(&animation, s_bar);
    lv_anim_set_exec_cb(&animation, bar_height);
    lv_anim_set_values(&animation, lv_obj_get_height(s_bar), expanded ? BAR_EXPANDED_H : BAR_H);
    lv_anim_set_time(&animation, 120);
    lv_anim_set_path_cb(&animation, lv_anim_path_ease_out);
    lv_anim_start(&animation);
    lv_obj_set_hidden(s_knob, !expanded);
    lv_obj_set_style_text_color(s_time_cur, lv_color_hex(expanded ? COLOR_BAR_FG : COLOR_TEXT), 0);
}

static void bar_position(int64_t ms)
{
    if (ms < 0) ms = 0;
    if (ms > s_seek_duration) ms = s_seek_duration;
    int width = (int)((ms * BAR_W + s_seek_duration / 2) / s_seek_duration);
    lv_obj_set_width(s_bar_fill, width);
    lv_obj_align(s_knob, LV_ALIGN_LEFT_MID, X_EDGE + width - UI_THEME(15, 3), BAR_Y - SCR_H / 2);
}

static void collapse_bar(void)
{
    if (!s_seek_session) return;
    s_dragging = false;
    s_seek_session = 0;
    lv_obj_clear_flag(s_bar, LV_OBJ_FLAG_USER_1);
    bar_resize(false);
}

static void bar_event(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESS_LOST) {
        s_dragging = false;
        return;
    }
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING && code != LV_EVENT_RELEASED) return;
    lv_point_t point;
    lv_indev_get_point(lv_indev_get_act(), &point);
    if (code == LV_EVENT_PRESSED) {
        s_press_x = point.x;
        s_dragging = false;
        return;
    }
    if (!s_seek_session) {
        if (code != LV_EVENT_RELEASED || swipe_consumed()) return;
        uint32_t session = music_player_seek_session();
        int64_t duration = music_player_duration_ms();
        if (!session || duration <= 0 || duration > INT32_MAX) {
            player_ui_show_toast(music_player_is_external() && !session ? "流播中，请缓存后重播再跳转" : "当前无法跳转", 1800);
            return;
        }
        s_seek_session = session;
        s_seek_duration = (int32_t)duration;
        lv_obj_add_flag(s_bar, LV_OBJ_FLAG_USER_1);
        bar_position(music_player_position_ms());
        bar_resize(true);
        return;
    }
    if (s_seek_session != music_player_seek_session()) {
        collapse_bar();
        return;
    }
    if (code == LV_EVENT_PRESSING) {
        if (!s_dragging && LV_ABS(point.x - s_press_x) < 5) return;
        s_dragging = true;
        lv_area_t bounds;
        lv_obj_get_coords(s_bar, &bounds);
        int offset = LV_CLAMP(0, point.x - bounds.x1, BAR_W);
        s_seek_target = (int32_t)((int64_t)offset * s_seek_duration / BAR_W);
        if (s_seek_target >= s_seek_duration) s_seek_target = s_seek_duration - 1;
        bar_position(s_seek_target);
        int seconds = s_seek_target / 1000;
        lv_label_set_text_fmt(s_time_cur, "%d:%02d", seconds / 60, seconds % 60);
    } else if (s_dragging) {
        s_dragging = false;
        if (!music_player_post_seek(s_seek_session, s_seek_target)) player_ui_show_toast("请稍后再试", 1000);
    } else if (!swipe_consumed()) {
        collapse_bar();
    }
}

static void playback_menu_clicked(lv_event_t *event)
{
    (void)event;
    if (!swipe_consumed()) local_eq_ui_show();
}

static void play_clicked_cb(lv_event_t *e)
{
    if (swipe_consumed()) {
        return;
    }
    (void)e;
    player_ui_dispatch_action(PLAYER_UI_ACT_PLAY_PAUSE);
}

/** 上一首/下一首图标共用的事件回调 */
static void prev_next_clicked_cb(lv_event_t *e)
{
    if (swipe_consumed()) {
        return;
    }
    player_ui_action_t act = (player_ui_action_t)(intptr_t)lv_event_get_user_data(e);
    player_ui_dispatch_action(act);
}

void player_ui_refresh_quick_panel(void)
{
    const void *cover = s_cover ? lv_image_get_src(s_cover) : NULL;
    quick_panel_track(s_title ? lv_label_get_text(s_title) : "", s_meta ? lv_label_get_text(s_meta) : "", cover, s_playing);
}

void player_ui_dispatch_action(player_ui_action_t act)
{
    if (online_ui_handle_action(act)) return;
    if (s_action_cb) {
        s_action_cb(act);
    } else if (act == PLAYER_UI_ACT_PLAY_PAUSE) {
        player_ui_set_playing(!s_playing);
    }
}

void player_ui_set_action_cb(player_ui_action_cb_t cb)
{
    s_action_cb = cb;
}

/**
 * 淡入淡出的执行回调：改整个控制层容器的透明度。
 *
 * 试过"给每个子对象各设一次 opa"以避开整层合成，实测帧时间仍是 35~39ms：
 * 成本不在合成层，而在每帧都要重画 460x460 背景（封面 423KB），单缓冲还得等
 * QSPI 传完（约 21ms）。所以保持整层淡出，简单且视觉一致。
 * 帧预算：约 35ms/帧，130ms 出 3~4 帧，配 ease_in_out 收尾利落。
 */
static void ui_opa_anim_cb(void *var, int32_t value)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)value, 0);
}

/** 淡出结束：真正藏起来，省掉后续无谓的绘制 */
static void ui_fade_done_cb(lv_anim_t *a)
{
    if (!s_ui_visible && a->var != NULL) {
        lv_obj_set_hidden((lv_obj_t *)a->var, true);
    }
}

/** 切换控制界面的显示/隐藏（点屏幕空白处触发） */
static bool deck_enabled;

void player_ui_apply_layout(void)
{
    if (!s_ui) return;
    lv_anim_del(s_ui, ui_opa_anim_cb);
    deck_enabled = music_vinyl() && turntable_create(s_scr, s_ui);
    if (deck_enabled) {
        turntable_cover(lv_image_get_src(s_cover));
        turntable_play(s_playing);
        turntable_order(s_order);
        turntable_show(true);
    } else turntable_destroy();
    s_ui_visible = !deck_enabled;
    lv_obj_set_hidden(s_ui, deck_enabled);
    ui_opa_anim_cb(s_ui, LV_OPA_COVER);
}

static void toggle_controls(void)
{
    if (s_ui == NULL) {
        return;
    }
    if (deck_enabled) return;
    if (s_ui_visible && (!s_cover || !lv_image_get_src(s_cover))) return;
    s_ui_visible = !s_ui_visible;
    if (s_ui_visible) {
        lv_obj_set_hidden(s_ui, false);
        ui_opa_anim_cb(s_ui, LV_OPA_TRANSP); /* 从全透明开始淡入 */
    }
    lv_anim_init(&s_ui_anim);
    lv_anim_set_var(&s_ui_anim, s_ui);
    lv_anim_set_exec_cb(&s_ui_anim, ui_opa_anim_cb);
    lv_anim_set_values(&s_ui_anim, s_ui_visible ? LV_OPA_TRANSP : LV_OPA_COVER,
                       s_ui_visible ? LV_OPA_COVER : LV_OPA_TRANSP);
    lv_anim_set_duration(&s_ui_anim, FADE_MS);
    lv_anim_set_path_cb(&s_ui_anim, lv_anim_path_ease_in_out);
    lv_anim_set_completed_cb(&s_ui_anim, ui_fade_done_cb);
    lv_anim_start(&s_ui_anim);
}

/**
 * 屏幕点击：只有"没被任何控件吃掉"的点击才会走到这里（按钮、可点图标都会先消费掉），
 * 也就是用户点的确实是背景空白处 → 切换控制界面。
 */
static void screen_clicked_cb(lv_event_t *e)
{
    (void)e;
    /* 划动（比如上划开菜单）时同一次抬起也会派发 CLICKED，别让它顺手收起控制层 */
    if (lvgl_port_touch_moved()) {
        return;
    }
    if (s_seek_session) collapse_bar();
    else if (deck_enabled) {
        lv_point_t pt;
        lv_indev_get_point(lv_indev_get_act(), &pt);
        turntable_panel(pt.y >= 345 && pt.x >= 380);
        if (pt.y >= 345 && pt.x < 80)
            player_ui_dispatch_action(PLAYER_UI_ACT_PLAY_PAUSE);
        else if (pt.x < 90 && pt.y < 90)
            local_eq_ui_show();
    } else toggle_controls();
}

#if UI_ANIM_SELFTEST
/* 临时自测：自动开关控制层 6 次，用 lvgl_port 的"一帧耗时"日志量动画期间的帧时间 */
static void anim_selftest_cb(lv_timer_t *t)
{
    static int n;

    toggle_controls();
    if (++n >= 6) {
        lv_timer_delete(t);
    }
}
#endif/**
 * 播放页的滑动手势：右滑 → 歌词页；左滑 → 歌曲列表页。
 *
 * 判定由 lvgl_port 的手势轮询统一做（20ms 采一次坐标），这里只决定"去哪"。
 * 只在控制界面亮着时响应，否则看图时随手一划就跳走了。
 */
static void player_swipe_cb(lv_dir_t dir)
{
    turntable_panel(false);
    collapse_bar();
    if (lyrics_ui_is_visible() || list_ui_is_visible() || menu_ui_is_visible() ||
        menu_list_ui_is_visible() || online_ui_is_visible()) {
        return;
    }
    const void *cover = (s_cover != NULL) ? lv_image_get_src(s_cover) : NULL;
    if (dir == LV_DIR_LEFT) {
        if (online_ui_has_track() && online_ui_switching()) return;
        lyrics_ui_show(cover); /* 左滑：歌词页（右滑是"返回"的方向，留给菜单） */
    } else if (dir == LV_DIR_RIGHT) {
        if (online_ui_has_track()) {
            online_ui_reopen();
            return;
        }
        menu_list_ui_show(); /* 右滑：大列表菜单（播放队列 / 本地音乐 / 设置） */
    } else if (dir == LV_DIR_TOP && !online_ui_has_track()) {
        menu_ui_show(); /* 上划：3×3 网格菜单 */
    }
}
/** 从别的页面（歌词页/歌曲列表）返回播放页：屏幕对象一直活着，重新载入即可 */
void player_ui_resume(void)
{
    player_ui_set_order(s_order);
    if (online_ui_has_track() && !s_ui_visible) toggle_controls();
    lvgl_port_reset_gesture();                 /* 换页时把上一手的起点作废，否则紧接着的上划可能判不出方向 */
    lvgl_port_set_swipe_cb(player_swipe_cb);   /* 从别的页面回来，把播放页的手势装回去 */
    if (s_scr != NULL) {
        lv_screen_load(s_scr);
    }
}

static const lv_font_t *sub_font(void)
{
    const lv_font_t *font = font_ttf_get();
    return font ? font : &lv_font_montserrat_26;
}

static const lv_font_t *title_font(void)
{
    const lv_font_t *font = font_ttf_get_heading();
    return font ? font : sub_font();
}

void player_ui_apply_theme(void)
{
    if (!s_scr) return;
    const bool md3 = music_theme_md3();
    lv_obj_set_style_bg_opa(s_ui, md3 ? LV_OPA_60 : LV_OPA_50, 0);
    lv_obj_t *ring = lv_obj_get_parent(s_play_sym);
    lv_obj_set_size(ring, md3 ? 132 : 100, md3 ? 96 : 100);
    lv_obj_set_style_border_width(ring, md3 ? 0 : 2, 0);
    lv_obj_set_style_border_color(ring, lv_color_white(), 0);
    lv_obj_set_style_bg_color(ring, md3 ? lv_color_hex(MUSIC_PRIMARY) : lv_color_white(), 0);
    lv_obj_set_style_bg_color(ring, md3 ? lv_color_hex(MUSIC_ON_SELECTED) : lv_color_white(), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(ring, md3 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(ring, md3 ? LV_OPA_COVER : LV_OPA_20, LV_STATE_PRESSED);
    for (unsigned i = 0; i < 2; ++i) {
        lv_obj_t *skip = s_skip[i];
        lv_obj_set_style_text_color(skip, lv_color_hex(COLOR_ICON), 0);
        lv_obj_set_style_pad_hor(skip, md3 ? 20 : 0, 0);
        lv_obj_set_style_pad_ver(skip, md3 ? 14 : 0, 0);
        lv_obj_set_style_radius(skip, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(skip, lv_color_hex(MUSIC_SECONDARY_BG), 0);
        lv_obj_set_style_bg_opa(skip, md3 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(skip, md3 ? LV_OPA_70 : LV_OPA_TRANSP, LV_STATE_PRESSED);
        lv_obj_set_style_text_opa(skip, md3 ? LV_OPA_COVER : LV_OPA_60, LV_STATE_PRESSED);
        lv_obj_set_ext_click_area(skip, md3 ? 12 : 28);
    }
    bar_height(s_bar, BAR_H);
    lv_obj_set_size(s_knob, md3 ? 6 : 30, md3 ? 32 : 30);
    lv_obj_set_style_text_color(s_menu_icon, lv_color_hex(COLOR_ICON), 0);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_text_color(s_title, lv_color_hex(COLOR_TITLE), 0);
    lv_obj_set_style_text_color(s_meta, lv_color_hex(COLOR_META), 0);
    lv_obj_set_style_text_color(s_info, lv_color_hex(COLOR_META_DIM), 0);
    lv_obj_set_style_text_color(s_play_sym, md3 ? lv_color_hex(MUSIC_INK) : lv_color_white(), 0);
    lv_obj_set_style_text_color(s_time_cur, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_text_color(s_time_total, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(COLOR_BAR_BG), 0);
    lv_obj_set_style_bg_color(s_bar_fill, lv_color_hex(COLOR_BAR_FG), 0);
    lv_obj_set_style_bg_color(s_knob, md3 ? lv_color_hex(MUSIC_ON_SELECTED) : lv_color_white(), 0);
    lv_obj_set_style_text_color(s_order_badge, lv_color_hex(COLOR_ORDER_ON), 0);
    lv_obj_set_style_bg_color(s_toast, lv_color_hex(COLOR_TOAST_BG), 0);
    lv_obj_set_style_border_color(s_toast, lv_color_hex(COLOR_TOAST_BD), 0);
    lv_obj_set_style_text_color(s_toast_label, lv_color_hex(COLOR_TOAST_TEXT), 0);
    player_ui_set_playing(s_playing);
    player_ui_set_order(s_order);
}

void player_ui_show(void)
{
    s_scr = lv_obj_create(NULL); /* 独立屏幕：自动把旧界面藏起来 */
    lv_obj_remove_style_all(s_scr);
    lv_obj_set_size(s_scr, SCR_W, SCR_H);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr, false);
    /* 屏幕本身可点：点在没有控件的空白处时由它接管，用来收起/唤出控制层 */
    lv_obj_set_clickable(s_scr, true);
    lvgl_port_set_swipe_cb(player_swipe_cb);
    lv_obj_add_event_cb(s_scr, screen_clicked_cb, LV_EVENT_CLICKED, NULL);

    s_ui_visible = true;

    s_cover = lv_image_create(s_scr);
    lv_obj_remove_style_all(s_cover);
    lv_obj_set_size(s_cover, SCR_W, SCR_H);
    lv_obj_set_pos(s_cover, 0, 0);
    lv_image_set_inner_align(s_cover, LV_IMAGE_ALIGN_CENTER);
    lv_obj_set_clickable(s_cover, false);
    lv_obj_set_scrollable(s_cover, false);
    lv_obj_set_hidden(s_cover, true); /* 没有封面时整层不参与绘制 */

    /* ---- 控制层容器：所有控件都挂在它下面 ----
     * 点背景空白处可以整体淡出/淡入，做"沉浸看封面"的效果。容器自己不拦截
     * 触摸、不滚动，透明度变化时 LVGL 会把整棵子树合成一层再统一变透明。 */
    s_ui = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_ui);
    lv_obj_set_size(s_ui, SCR_W, SCR_H);
    lv_obj_set_pos(s_ui, 0, 0);
    lv_obj_set_style_bg_color(s_ui, lv_color_black(), 0);
    lv_obj_set_clickable(s_ui, false);
    lv_obj_set_scrollable(s_ui, false);

    /* ---- 顶部曲目信息：歌名（白）+ 副行（浅灰）----
     * 歌名可能是中文：优先用 SD 卡上的 TTF，没有就退到取模的 26px 位图字体
     * （font_lyrics_26 里是 GB2312 一级常用字，歌名基本够用）。
     * 文字超宽用省略号、不换行，免得把下面的按钮往下挤。 */
    s_title = lv_label_create(s_ui);
    lv_obj_remove_style_all(s_title);
    lv_label_set_text(s_title, "");
    lv_obj_set_width(s_title, SCR_W - 2 * X_EDGE);
    lv_obj_set_height(s_title, TITLE_H); /* 定高：无论如何只占一行，绝不往下压 */
    /* 超长歌名循环滚动：滚动时长由 anim_duration 控制，静下来也不留省略号 */
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    lv_obj_set_style_anim_duration(s_title, 12000, 0);
    lv_obj_set_style_text_align(s_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_title, title_font(), 0);
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, TITLE_Y);

    s_meta = lv_label_create(s_ui);
    lv_obj_remove_style_all(s_meta);
    lv_label_set_text(s_meta, "");
    lv_obj_set_width(s_meta, SCR_W - 2 * X_EDGE);
    lv_obj_set_height(s_meta, META_H);
    lv_label_set_long_mode(s_meta, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(s_meta, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_meta, sub_font(), 0);
    lv_obj_align(s_meta, LV_ALIGN_TOP_MID, 0, META_Y);

    /* 文件信息行：格式 | 采样率 | 位深。比演唱者再暗一档，视觉上退到第二层 */
    s_info = lv_label_create(s_ui);
    lv_obj_remove_style_all(s_info);
    lv_label_set_text(s_info, "");
    lv_obj_set_width(s_info, SCR_W - 2 * X_EDGE);
    lv_obj_set_height(s_info, META_H);
    lv_label_set_long_mode(s_info, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(s_info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_info, sub_font(), 0);
    lv_obj_align(s_info, LV_ALIGN_TOP_MID, 0, INFO_Y);

    /* ---- 主控制排：上一首 / 播放 / 下一首 ---- */
    lv_obj_t *prev = create_icon(s_ui, LV_SYMBOL_PREV, &lv_font_montserrat_40, COLOR_ICON, X_PREV,
                                 ROW_MAIN_Y);
    lv_obj_t *next = create_icon(s_ui, LV_SYMBOL_NEXT, &lv_font_montserrat_40, COLOR_ICON, X_NEXT,
                                 ROW_MAIN_Y);
    /* 图标字形本身很小，外扩点击区域，手指才好点中 */
    s_skip[0] = prev;
    s_skip[1] = next;
    lv_obj_set_clickable(prev, true);
    lv_obj_set_clickable(next, true);
    lv_obj_add_event_cb(prev, prev_next_clicked_cb, LV_EVENT_CLICKED,
                        (void *)(intptr_t)PLAYER_UI_ACT_PREV);
    lv_obj_add_event_cb(next, prev_next_clicked_cb, LV_EVENT_CLICKED,
                        (void *)(intptr_t)PLAYER_UI_ACT_NEXT);
    /* 按压反馈：按下时缩到 95% 并压暗，触摸链路延迟压下来之后靠它给手感 */

    lv_obj_t *ring = create_play_button(s_ui, SCR_W / 2, ROW_MAIN_Y);
    s_play_sym = lv_label_create(ring);
    lv_obj_remove_style_all(s_play_sym);
    lv_obj_set_style_text_font(s_play_sym, &lv_font_montserrat_40, 0);
    lv_obj_set_clickable(s_play_sym, false);
    lv_obj_add_event_cb(ring, play_clicked_cb, LV_EVENT_CLICKED, NULL);

    /* ---- 时间：左当前 / 右总长 ---- */
    s_time_cur = lv_label_create(s_ui);
    lv_obj_remove_style_all(s_time_cur);
    lv_label_set_text(s_time_cur, "0:00");
    lv_obj_set_style_text_font(s_time_cur, &lv_font_montserrat_20, 0);
    lv_obj_align(s_time_cur, LV_ALIGN_TOP_LEFT, X_EDGE, ROW_TIME_Y - 12);

    s_time_total = lv_label_create(s_ui);
    lv_obj_remove_style_all(s_time_total);
    lv_label_set_text(s_time_total, "0:00");
    lv_obj_set_style_text_font(s_time_total, &lv_font_montserrat_20, 0);
    lv_obj_align(s_time_total, LV_ALIGN_TOP_RIGHT, -X_EDGE, ROW_TIME_Y - 12);

    /* ---- 进度条：底色胶囊 + 内部已播放条 ---- */
    s_bar = lv_obj_create(s_ui);
    lv_obj_remove_style_all(s_bar);
    lv_obj_set_size(s_bar, BAR_W, BAR_H);
    lv_obj_set_style_radius(s_bar, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_bar, false);
    lv_obj_set_ext_click_area(s_bar, 18);
    lv_obj_align(s_bar, LV_ALIGN_CENTER, 0, BAR_Y - SCR_H / 2);
    lv_obj_add_event_cb(s_bar, bar_event, LV_EVENT_ALL, NULL);

    s_bar_fill = lv_obj_create(s_bar);
    lv_obj_remove_style_all(s_bar_fill);
    lv_obj_set_size(s_bar_fill, 0, BAR_H);
    lv_obj_set_style_radius(s_bar_fill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_bar_fill, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_bar_fill, false);
    lv_obj_set_scrollable(s_bar_fill, false);
    lv_obj_align(s_bar_fill, LV_ALIGN_LEFT_MID, 0, 0);

    s_knob = lv_obj_create(s_ui);
    lv_obj_remove_style_all(s_knob);
    lv_obj_set_style_radius(s_knob, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_knob, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_knob, false);
    lv_obj_set_scrollable(s_knob, false);
    lv_obj_set_hidden(s_knob, true);

    /* ---- 底部：播放顺序（左，可点） / 菜单（右） ---- */
    s_order_icon = create_icon(s_ui, LV_SYMBOL_LOOP, &lv_font_montserrat_32, COLOR_ICON, 44,
                               ROW_BOTTOM_Y);
    lv_obj_set_clickable(s_order_icon, true);
    lv_obj_add_event_cb(s_order_icon, prev_next_clicked_cb, LV_EVENT_CLICKED,
                        (void *)(intptr_t)PLAYER_UI_ACT_ORDER);
    press_feedback_attach(s_order_icon);

    /* 单曲循环的角标：小一号的"1"，挂在图标右下角 */
    s_order_badge = lv_label_create(s_order_icon);
    lv_obj_remove_style_all(s_order_badge);
    lv_label_set_text(s_order_badge, "1");
    lv_obj_set_style_text_font(s_order_badge, &lv_font_montserrat_14, 0);
    lv_obj_align(s_order_badge, LV_ALIGN_BOTTOM_RIGHT, 1, 1);
    lv_obj_set_hidden(s_order_badge, true);

    s_menu_icon = create_icon(s_ui, LV_SYMBOL_BARS, &lv_font_montserrat_32, COLOR_ICON,
                              SCR_W - 44, ROW_BOTTOM_Y);
    lv_obj_set_clickable(s_menu_icon, true);
    lv_obj_set_ext_click_area(s_menu_icon, 18);
    lv_obj_add_event_cb(s_menu_icon, playback_menu_clicked, LV_EVENT_CLICKED, NULL);
    press_feedback_attach(s_menu_icon);

    /* ---- 顶部提示条（默认隐藏，用来报"解码失败"这类一次性状态） ----
     * 挂在屏幕而不是控制层：收起了控制界面时，错误提示仍然要看得到。 */
    s_toast = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_toast);
    lv_obj_set_size(s_toast, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(s_toast, SCR_W - 40, 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_toast, 12, 0);
    lv_obj_set_style_border_width(s_toast, 1, 0);
    lv_obj_set_style_pad_hor(s_toast, 16, 0);
    lv_obj_set_style_pad_ver(s_toast, 10, 0);
    /* 提示条绝不拦截触摸：否则弹出来那几秒按钮全点不动 */
    lv_obj_set_clickable(s_toast, false);
    lv_obj_set_scrollable(s_toast, false);
    lv_obj_align(s_toast, LV_ALIGN_TOP_MID, 0, 14);

    s_toast_label = lv_label_create(s_toast);
    lv_obj_set_style_text_align(s_toast_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_toast_label, &lv_font_montserrat_16, 0);
    lv_label_set_text(s_toast_label, "");
    lv_obj_center(s_toast_label);
    lv_obj_set_hidden(s_toast, true);

    player_ui_apply_theme();
    player_ui_apply_layout();
    lv_screen_load(s_scr);

    /* 播放页稳定之后，把歌曲列表页在后台预建好：左滑进来直接上屏，不再现场铺 64 行 */
    list_ui_prebuild_soon();

#if UI_ANIM_SELFTEST
    /* 8 秒后开始自动开关控制层，每 1.5 秒一次，共 6 次 */
    lv_timer_t *anim_t = lv_timer_create(anim_selftest_cb, 1500, NULL);
    lv_timer_set_repeat_count(anim_t, 6);
    (void)anim_t;
#endif
}

/** 提示条到点自动收起 */
static void toast_hide_cb(lv_timer_t *t)
{
    (void)t;
    /* 一次性定时器（repeat_count = 1）跑完这一拍就被 LVGL 自己删掉了
     * （lv_timer.c 的 lv_timer_exec：repeat_count 归零且 auto_delete 就 delete）。
     * 这里必须把指针清空，否则下一句 player_ui_show_toast() 会
     * lv_timer_set_period/reset/resume 到一个已释放的结构体上 —— 堆会被踩坏。 */
    s_toast_timer = NULL;
    if (s_toast) {
        lv_obj_set_hidden(s_toast, true);
    }
}

void player_ui_show_toast(const char *text, uint32_t auto_hide_ms)
{
    if (s_toast == NULL || s_toast_label == NULL) {
        return;
    }
    /* 中文必须用 SD 卡上的 TTF；没有 TTF（无卡）时退回 Montserrat，只显示 ASCII */
    const lv_font_t *font = font_ttf_get();
    lv_obj_set_style_text_font(s_toast_label, font ? font : &lv_font_montserrat_16, 0);
    lv_label_set_text(s_toast_label, text ? text : "");
    lv_obj_set_hidden(s_toast, false);
    lv_obj_move_foreground(s_toast);

    if (auto_hide_ms == 0) {
        return;
    }
    if (s_toast_timer == NULL) {
        s_toast_timer = lv_timer_create(toast_hide_cb, auto_hide_ms, NULL);
        lv_timer_set_repeat_count(s_toast_timer, 1);
    } else {
        /* 上一次的 repeat_count 用完会把定时器挂起，这里重新武装 */
        lv_timer_set_period(s_toast_timer, auto_hide_ms);
        lv_timer_set_repeat_count(s_toast_timer, 1);
        lv_timer_reset(s_toast_timer);
        lv_timer_resume(s_toast_timer);
    }
}

void player_ui_hide_toast(void)
{
    if (s_toast) {
        lv_obj_set_hidden(s_toast, true);
    }
}

void player_ui_set_progress(uint8_t percent)
{
    if (!s_bar_fill || s_seek_session) {
        return;
    }
    if (percent > 100) {
        percent = 100;
    }
    int32_t w = (int32_t)((uint32_t)BAR_W * percent / 100u);
    lv_obj_set_width(s_bar_fill, w);
}

void player_ui_set_time(const char *current, const char *total)
{
    if (s_seek_session && s_seek_session != music_player_seek_session()) collapse_bar();
    if (s_dragging || music_player_seek_pending()) return;
    if (s_seek_session) bar_position(music_player_position_ms());
    if (current && s_time_cur) {
        lv_label_set_text(s_time_cur, current);
    }
    if (total && s_time_total) {
        lv_label_set_text(s_time_total, total);
    }
}

void player_ui_set_playing(bool playing)
{
    if (s_seek_session && s_seek_session != music_player_seek_session()) collapse_bar();
    s_playing = playing;
    turntable_play(playing);
    if (quick_panel_visible()) player_ui_refresh_quick_panel();
    if (s_play_sym) {
        lv_obj_set_style_radius(lv_obj_get_parent(s_play_sym), playing && music_theme_md3() ? 28 : LV_RADIUS_CIRCLE, 0);
        lv_label_set_text_static(s_play_sym, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
        lv_obj_align(s_play_sym, LV_ALIGN_CENTER, playing ? 0 : 2, 2);
    }
}

void player_ui_set_order(int order)
{
    if (order < 0 || order > 2) {
        order = 0;
    }
    s_order = order;
    turntable_order(order);
    if (s_order_icon == NULL) {
        return;
    }
    if (online_ui_has_track()) {
        lv_label_set_text(s_order_icon, LV_SYMBOL_LIST);
        lv_obj_set_style_text_color(s_order_icon, lv_color_hex(COLOR_ICON), 0);
        lv_obj_set_hidden(s_order_badge, true);
        return;
    }
    /* 顺序：循环箭头（白）；单曲：循环箭头（青）+ 角标"1"；随机：交叉箭头（青） */
    const char *sym = (order == 2) ? LV_SYMBOL_SHUFFLE : LV_SYMBOL_LOOP;
    const uint32_t color = (order == 0) ? COLOR_ICON : COLOR_ORDER_ON;
    lv_label_set_text(s_order_icon, sym);
    lv_obj_set_style_text_color(s_order_icon, lv_color_hex(color), 0);
    if (s_order_badge != NULL) {
        lv_obj_set_hidden(s_order_badge, order != 1);
        lv_obj_set_style_text_color(s_order_badge, lv_color_hex(COLOR_ORDER_ON), 0);
    }
}

/** 顶部曲目信息：歌名 / 演唱者 / 文件信息，三行各自独立
 *
 * artist 或 info 传 NULL 就当空串（例如没读到标签、格式还没解析出来）。 */
void player_ui_set_track_info(const char *title, const char *artist, const char *info)
{
    if (s_title != NULL) {
        /* 字体可能在开机后才加载好（TTF 在 SD 卡上），每次顺手纠正一次 */
        const lv_font_t *f = title_font();
        if (lv_obj_get_style_text_font(s_title, 0) != f) {
            lv_obj_set_style_text_font(s_title, f, 0);
        }
        /* 高度跟随行高：SCROLL_CIRCULAR 在"标签比行高矮"时会退化成上下滚 */
        lv_obj_set_height(s_title, lv_font_get_line_height(f));
        lv_label_set_text(s_title, (title != NULL) ? title : "");
    }
    const lv_font_t *sf = sub_font();
    if (s_meta != NULL) {
        if (lv_obj_get_style_text_font(s_meta, 0) != sf) {
            lv_obj_set_style_text_font(s_meta, sf, 0);
        }
        lv_label_set_text(s_meta, (artist != NULL) ? artist : "");
        if (quick_panel_visible()) player_ui_refresh_quick_panel();
    }
    if (s_info != NULL) {
        if (lv_obj_get_style_text_font(s_info, 0) != sf) {
            lv_obj_set_style_text_font(s_info, sf, 0);
        }
        lv_label_set_text(s_info, (info != NULL) ? info : "");
    }
}


void player_ui_set_cover(const void *src)
{
    if (s_cover == NULL) {
        return;
    }
    turntable_cover(src);
    if (src == NULL) {
        lv_image_set_src(s_cover, NULL);
        if (quick_panel_visible()) quick_panel_cover(NULL);
        lv_obj_set_hidden(s_cover, true);
        if (!deck_enabled && !s_ui_visible) toggle_controls();
        return;
    }
    /* 画布是 CPU1 上的解码任务写的，而读它的是 CPU0 上的绘制：那份失效由
       cover_art 的 commit_canvas() 用 esp_ipc_call_blocking(0, ...) 在 CPU0 上做掉
       （在 CPU1 上做 M2C 只能清 CPU1 自己的 L1，对 CPU0 无效）。这里不要再做。 */
    lv_image_set_src(s_cover, src);
    if (quick_panel_visible()) quick_panel_cover(src);
    lv_obj_set_hidden(s_cover, false);
    /* 换图不改变尺寸，但内容变了，整块区域都要重画一次 */
    lv_obj_invalidate(s_scr);
}

void player_ui_destroy(void)
{
    turntable_destroy();
    deck_enabled = false;
    /* 歌词页是挂在当前屏幕上的独立页面，屏幕被删之前先把它拆掉（它会引用封面 dsc） */
    if (lyrics_ui_is_visible()) {
        lyrics_ui_hide();
    }
    if (s_scr) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    s_ui = NULL;
    s_cover = NULL;
    s_seek_session = 0;
    s_dragging = false;
    s_bar = NULL;
    s_knob = NULL;
    s_bar_fill = NULL;
    s_time_cur = NULL;
    s_time_total = NULL;
    s_play_sym = NULL;
    s_title = NULL;
    s_meta = NULL;
    s_info = NULL;
    s_menu_icon = NULL;
    s_order_icon = NULL;
    s_order_badge = NULL;
    s_toast = NULL;
    s_toast_label = NULL;
    if (s_toast_timer) {
        lv_timer_delete(s_toast_timer);
        s_toast_timer = NULL;
    }
}
