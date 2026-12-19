#pragma once

#include "lvgl.h"

bool quick_panel_swipe(lv_dir_t direction);
bool quick_panel_visible(void);
bool quick_panel_update_volume(int level);
void quick_panel_track(const char *title, const char *artist, const void *cover, bool playing);
void quick_panel_cover(const void *cover);
