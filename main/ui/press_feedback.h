#ifndef PRESS_FEEDBACK_H
#define PRESS_FEEDBACK_H

#include "lvgl.h"

/**
 * @brief 给一个可点击对象挂上按压反馈（同一个对象只需调一次）
 *
 * 只对可点击对象有效——不是 clickable 的对象永远不会进入 LV_STATE_PRESSED。
 *
 * @param obj 目标对象（按钮容器或其图标标签都可以）
 */
void press_feedback_attach(lv_obj_t *obj);

#endif /* PRESS_FEEDBACK_H */
