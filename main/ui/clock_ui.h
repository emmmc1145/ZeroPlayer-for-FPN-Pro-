#pragma once

#include "core/ui/lvgl_port.h"

typedef enum {
    CLOCK_MANUAL,
    CLOCK_STOP,
} clock_page_t;

void clock_ui_show(clock_page_t page, lvgl_port_swipe_cb_t return_swipe);
