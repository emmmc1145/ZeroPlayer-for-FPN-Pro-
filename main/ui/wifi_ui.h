#pragma once
#include "lvgl.h"
bool wifi_ui_list_visible(void);
void wifi_ui_show(lv_obj_t *parent, void (*closed)(void));
