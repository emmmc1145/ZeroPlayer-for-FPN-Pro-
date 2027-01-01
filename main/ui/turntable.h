#pragma once
#include "lvgl.h"
bool turntable_create(lv_obj_t *parent, lv_obj_t *controls);
void turntable_cover(const lv_img_dsc_t *src);
void turntable_show(bool visible);
void turntable_play(bool playing);
void turntable_order(int order);
void turntable_panel(bool toggle);
void turntable_destroy(void);
