/**
 * @file press_feedback.h
 * @brief 按钮按压反馈：按下时轻微缩小 + 变暗，松开回弹
 *
 * 触摸改成"中断立即唤醒"之后，从手指落点到界面响应只剩一帧左右的延迟，
 * 此时最影响手感的不再是输入链路，而是**有没有反馈**——手指按下去，
 * 画面必须立刻动，否则用户会怀疑没点中，于是又按一次（切歌就会跳两首）。
 *
 * 这里用 LVGL 自带的样式过渡（lv_style_transition_dsc_t）实现，
 * 不是手写 lv_anim：
 *   1) 只要把"按下态"的值写进 LV_STATE_PRESSED 选择器，LVGL 会在状态
 *      切换时自动插值，省掉一堆动画回调与相位管理；
 *   2) 手指滑出按钮（PRESS_LOST）时状态自然回落，动画也跟着回弹，
 *      不会像自管动画那样卡在中间值。
 */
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
