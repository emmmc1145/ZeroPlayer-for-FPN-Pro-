/**
 * @file press_feedback.c
 * @brief 按钮按压反馈的实现（样式过渡 + 缩放/不透明度）
 */
#include "ui/press_feedback.h"

/* 按下时缩到 95%（LV_IMG_ZOOM_NONE=256 表示原尺寸）：
   460×460 屏上的按钮只有 40~100px，缩太多会像"抖了一下"而不是"按下去"。
   注：LVGL 8.4 只有一个各向同性的变换缩放属性 LV_STYLE_TRANSFORM_ZOOM，
   没有 9.x 的 transform_scale_x/y 两个独立属性。 */
#define PRESS_ZOOM     244

/* 按下时降到 80% 不透明度，配合缩放形成"压暗"的手感 */
#define PRESS_OPA       LV_OPA_80

/* 进按压态要快（跟手），回弹稍慢（有余量，看着不戛然而止） */
#define PRESS_IN_MS     90
#define PRESS_OUT_MS    130

/* 需要插值的属性：变换缩放与整体不透明度 */
static const lv_style_prop_t s_trans_props[] = {
    LV_STYLE_TRANSFORM_ZOOM,
    LV_STYLE_OPA,
    0, /* 以 0 结尾 */
};

/* 两个方向各一条过渡描述：按下用短的，回弹用长的。
   这两个结构体必须一直有效（LVGL 只存指针），所以放静态区。 */
static lv_style_transition_dsc_t s_trans_in;
static lv_style_transition_dsc_t s_trans_out;
static bool s_trans_ready;

static void transition_init_once(void)
{
    if (s_trans_ready) {
        return;
    }
    lv_style_transition_dsc_init(&s_trans_in, s_trans_props, lv_anim_path_ease_out,
                                 PRESS_IN_MS, 0, NULL);
    lv_style_transition_dsc_init(&s_trans_out, s_trans_props, lv_anim_path_ease_out,
                                 PRESS_OUT_MS, 0, NULL);
    s_trans_ready = true;
}

void press_feedback_attach(lv_obj_t *obj)
{
    if (obj == NULL) {
        return;
    }
    transition_init_once();

    /* 缩放要围绕对象自身中心。LVGL 的默认 pivot 是 (0,0) 即左上角，
       不改的话按钮会朝右下"缩进去"，看着像位移而不是按下。 */
    lv_obj_set_style_transform_pivot_x(obj, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(obj, LV_PCT(50), 0);

    /* ---- 常态：原尺寸、完全不透明 ---- */
    lv_obj_set_style_transform_zoom(obj, LV_IMG_ZOOM_NONE, 0);
    lv_obj_set_style_opa(obj, LV_OPA_COVER, 0);

    /* ---- 按压态：缩小 + 压暗 ---- */
    lv_obj_set_style_transform_zoom(obj, PRESS_ZOOM, LV_STATE_PRESSED);
    lv_obj_set_style_opa(obj, PRESS_OPA, LV_STATE_PRESSED);

    /* ---- 过渡：进入按压态用 s_trans_in，回落到常态用 s_trans_out ---- */
    lv_obj_set_style_transition(obj, &s_trans_in, LV_STATE_PRESSED);
    lv_obj_set_style_transition(obj, &s_trans_out, 0);
}
