/**
 * @file app_ui.h
 * @brief 基础显示验证界面
 *
 * 界面目的：一眼看出"通路是否全部正常"——
 *   文字（字体/字形）| 圆环（矢量绘制/动画）| 三色块（RGB 顺序是否颠倒）
 *   运行秒数（LVGL 任务与定时器是否在跑）
 *
 * @note 所有函数都必须在持 LVGL 锁的情况下调用。
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 创建（或重建）验证界面 */
void app_ui_create(void);

/**
 * @brief 更新右上角的 SD 卡状态文字（支持 \n 换行）
 *
 * @param text 形如 "SD 已挂载\n29.7 GB · 40 MHz\n读 20.1 MB/s"；NULL 按空串处理
 * @note 必须在持 LVGL 锁的情况下调用。
 */
void app_ui_set_sd_info(const char *text);

#ifdef __cplusplus
}
#endif
