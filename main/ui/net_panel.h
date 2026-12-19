#pragma once
#include "lvgl.h"
#include "music_palette.h"
#include "font_menu_30.h"
#include "core/ui/font_ttf.h"
#include "core/ui/lvgl_port.h"
static inline lv_obj_t *net_panel(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj,460,460);
    lv_obj_clear_flag(obj,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(obj,lv_color_hex(MUSIC_BG),0);
    lv_obj_set_style_bg_opa(obj,LV_OPA_COVER,0);
    const lv_font_t *font = font_ttf_get();
    lv_obj_set_style_text_font(obj,font ? font : &font_menu_30,0);
    lv_obj_set_style_text_color(obj,lv_color_hex(MUSIC_WHITE),0);
    return obj;
}
static inline lv_obj_t *net_btn(lv_obj_t *parent,int x,int y,int w,const char *text,lv_event_cb_t cb,void *data)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b,w,52);
    lv_obj_set_pos(b,x,y);
    lv_obj_set_style_bg_color(b,lv_color_hex(MUSIC_SURFACE),0);
    lv_obj_set_style_bg_color(b,lv_color_hex(MUSIC_PRESSED),LV_STATE_PRESSED);
    lv_obj_set_style_text_color(b,lv_color_hex(MUSIC_MINT),0);
    lv_obj_set_style_text_font(b,lv_obj_get_style_text_font(parent,0),0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l,text);
    lv_obj_set_width(l,w-16);
    lv_label_set_long_mode(l,LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b,cb,LV_EVENT_CLICKED,data);
    return b;
}
