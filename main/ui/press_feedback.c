#include "ui/press_feedback.h"

/* Local opacity changes avoid allocating a layer for a scaled widget. */
void press_feedback_attach(lv_obj_t *obj)
{
    if (!obj) return;
    if (lv_obj_get_style_bg_opa(obj, LV_PART_MAIN) == LV_OPA_COVER) {
        lv_obj_set_style_bg_opa(obj, LV_OPA_70, LV_STATE_PRESSED);
    } else {
        lv_obj_set_style_text_opa(obj, LV_OPA_60, LV_STATE_PRESSED);
    }
}
