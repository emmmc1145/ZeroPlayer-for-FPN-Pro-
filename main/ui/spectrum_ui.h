#pragma once
#include "lvgl.h"

// One plot per boot mode. Deleting the parent also stops the PCM tap.
lv_obj_t *spectrum_ui_create(lv_obj_t *parent, int y);
