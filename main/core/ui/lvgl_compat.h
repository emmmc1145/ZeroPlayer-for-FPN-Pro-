/**
 * @file lvgl_compat.h
 * @brief LVGL 8.4 兼容层：把工程里沿用自 9.x 的命名映射到 8.4 的 API。
 *
 * 2026-12 降级到 8.4.0 时，业务代码不改调用点，由 main/CMakeLists.txt 用
 * `-include lvgl_compat.h` 强制包含本文件。这里只做"等价改名/等价内联"，
 * 真正的行为差异（图像描述符字段、变换属性、PA/字体 API 等）在对应文件里手工改。
 */
#pragma once

#include "lvgl.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

/* ---------- 类型与常量 ---------- */
#define lv_image_dsc_t          lv_img_dsc_t
#define lv_intptr_t             intptr_t
#define LV_SCALE_NONE           LV_IMG_ZOOM_NONE
#define LV_IMAGE_HEADER_MAGIC   0

/* 9.x 的图片对齐枚举（8.4 没有 inner_align；我们的图都是 460x460 原尺寸，1:1 贴） */
#define LV_IMAGE_ALIGN_CENTER   0
#define LV_IMAGE_ALIGN_STRETCH  1

/* 9.x 的 label 长文本模式命名（8.4 枚举少了 _MODE_ 段） */
#define LV_LABEL_LONG_MODE_WRAP            LV_LABEL_LONG_WRAP
#define LV_LABEL_LONG_MODE_DOTS            LV_LABEL_LONG_DOT
#define LV_LABEL_LONG_MODE_SCROLL          LV_LABEL_LONG_SCROLL
#define LV_LABEL_LONG_MODE_SCROLL_CIRCULAR LV_LABEL_LONG_SCROLL_CIRCULAR
#define LV_LABEL_LONG_MODE_CLIP            LV_LABEL_LONG_CLIP

/* ---------- 对象 ---------- */
/* 9.x 删除当前活动屏幕后会自动顶上来一块屏幕（否则 lv_scr_act() 为 NULL，
   9.x 的 lv_screen_load 不会把 NULL 交给 lv_obj_set_pos）；8.4 删掉 act_scr
   只是把它置 NULL，紧接着 lv_scr_load() 里的 lv_obj_set_pos(lv_scr_act(), 0, 0)
   就会空指针崩溃。这里在删屏幕前先把另一块屏幕顶上去（没有就建一块空白屏），
   保证调用方随后 lv_scr_load(new) 时 lv_scr_act() 一定非空。 */
static inline void lv_obj_delete(lv_obj_t *obj)
{
    if (obj == NULL) {
        return;
    }
    if (lv_obj_get_parent(obj) == NULL) { /* 屏幕对象没有父 */
        lv_disp_t *disp = lv_obj_get_disp(obj);
        if (disp != NULL && disp->act_scr == obj) {
            lv_obj_t *next = NULL;
            for (uint32_t i = 0; i < disp->screen_cnt; i++) {
                if (disp->screens[i] != obj) {
                    next = disp->screens[i];
                    break;
                }
            }
            if (next == NULL) {
                next = lv_obj_create(NULL); /* 只剩这一块屏：先建一块空白屏顶上 */
            }
            if (next != NULL) {
                lv_scr_load(next);
            }
        }
    }
    lv_obj_del(obj);
}

static inline void lv_obj_set_hidden(lv_obj_t *obj, bool en)
{
    if (en) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static inline bool lv_obj_is_hidden(const lv_obj_t *obj)
{
    return lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

static inline void lv_obj_set_clickable(lv_obj_t *obj, bool en)
{
    if (en) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    }
}

static inline void lv_obj_set_scrollable(lv_obj_t *obj, bool en)
{
    if (en) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    } else {
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    }
}

static inline void lv_obj_set_scroll_momentum(lv_obj_t *obj, bool en)
{
    if (en) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    } else {
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    }
}

static inline void lv_obj_set_scroll_elastic(lv_obj_t *obj, bool en)
{
    if (en) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_SCROLL_ELASTIC);
    } else {
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLL_ELASTIC);
    }
}

static inline void lv_obj_remove_flag(lv_obj_t *obj, lv_obj_flag_t f)
{
    lv_obj_clear_flag(obj, f);
}

static inline void lv_obj_set_flag(lv_obj_t *obj, lv_obj_flag_t f, bool en)
{
    if (en) {
        lv_obj_add_flag(obj, f);
    } else {
        lv_obj_clear_flag(obj, f);
    }
}

static inline lv_obj_t *lv_screen_active(void)
{
    return lv_scr_act();
}

static inline void lv_screen_load(lv_obj_t *scr)
{
    lv_scr_load(scr);
}

static inline void lv_screen_load_anim(lv_obj_t *scr, lv_scr_load_anim_t anim_type,
                                       uint32_t time, uint32_t delay, bool auto_del)
{
    lv_scr_load_anim(scr, anim_type, time, delay, auto_del);
}

static inline lv_obj_t *lv_button_create(lv_obj_t *parent)
{
    return lv_btn_create(parent);
}

/* ---------- 定时器 ---------- */
static inline void lv_timer_delete(lv_timer_t *timer)
{
    lv_timer_del(timer);
}

static inline void *lv_timer_get_user_data(const lv_timer_t *timer)
{
    return (timer != NULL) ? timer->user_data : NULL;
}

/* ---------- 动画 ---------- */
static inline void lv_anim_set_duration(lv_anim_t *a, uint32_t duration)
{
    lv_anim_set_time(a, duration);
}

static inline void lv_anim_set_playback_duration(lv_anim_t *a, uint32_t duration)
{
    lv_anim_set_playback_time(a, duration);
}

static inline void lv_anim_set_completed_cb(lv_anim_t *a, lv_anim_ready_cb_t cb)
{
    lv_anim_set_ready_cb(a, cb);
}

static inline void lv_anim_delete(void *var, lv_anim_exec_xcb_t exec_cb)
{
    lv_anim_del(var, exec_cb);
}

/* ---------- 样式 ---------- */
static inline void lv_obj_set_style_anim_duration(lv_obj_t *obj, uint32_t value,
                                                  lv_style_selector_t selector)
{
    lv_obj_set_style_anim_time(obj, value, selector);
}

/* ---------- 输入设备 ---------- */
static inline lv_indev_t *lv_indev_active(void)
{
    return lv_indev_get_act();
}

/* ---------- 图片 ---------- */
static inline lv_obj_t *lv_image_create(lv_obj_t *parent)
{
    return lv_img_create(parent);
}

static inline void lv_image_set_src(lv_obj_t *obj, const void *src)
{
    lv_img_set_src(obj, src);
}

static inline const void *lv_image_get_src(lv_obj_t *obj)
{
    return lv_img_get_src(obj);
}

static inline void lv_image_set_inner_align(lv_obj_t *obj, int align)
{
    if (align == LV_IMAGE_ALIGN_STRETCH) {
        lv_img_set_size_mode(obj, LV_IMG_SIZE_MODE_REAL);
    }
}

/* ---------- 内存 ---------- */
#define lv_malloc(sz)       lv_mem_alloc((sz))
#define lv_realloc(p, sz)   lv_mem_realloc((p), (sz))
#define lv_free(p)          lv_mem_free((p))
#define lv_memzero(p, len)  memset((p), 0, (len))
