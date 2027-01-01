#include "app_ui.h"
#include "lvgl.h"
#include "music_palette.h"

static lv_obj_t *spinner;

void app_ui_create(void)
{
    lv_obj_t *screen = lv_scr_act();
    lv_obj_set_style_bg_color(screen, lv_color_hex(MUSIC_BG), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(screen, false);

    spinner = lv_spinner_create(screen, 950, 80);
    lv_obj_set_size(spinner, 86, 86);
    lv_obj_set_style_arc_width(spinner, 6, LV_PART_MAIN);
    lv_obj_set_style_arc_width(spinner, 6, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(spinner, lv_color_hex(MUSIC_SURFACE), LV_PART_MAIN);
    lv_obj_set_style_arc_color(spinner, lv_color_hex(MUSIC_MINT), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(spinner, true, LV_PART_INDICATOR);
    lv_obj_center(spinner);
}

void app_ui_finish(void)
{
    if (spinner) lv_obj_del(spinner);
    spinner = NULL;
}
