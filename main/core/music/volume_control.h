#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 音量范围 0~100（0 = 静音） */
#define VOLUME_LEVEL_MIN   0
#define VOLUME_LEVEL_MAX   100
/** 首次开机（NVS 里没有存档）时的默认音量：50 级 ≈ -30dB，正好一半 */
#define VOLUME_LEVEL_DEFAULT 50
/** 短按一次的步进（级 = %）：5%，按 20 下走完全程，手感比 1% 实在 */
#define VOLUME_STEP_SHORT   5
/** 长按连发的步进 */
#define VOLUME_STEP_REPEAT  5

/**
 * @brief 初始化音量控制：把默认音量写进 DAC。
 * @return ESP_OK 成功
 */
esp_err_t volume_control_init(void);
// UAC attenuation is session-only. The saved local volume sets the ceiling.
esp_err_t volume_control_usb_start(void);
void volume_control_usb_set(unsigned half_db, bool mute);
int volume_control_usb_readback(void); // half dB attenuation, -1 muted, -2 error


/**
 * @brief 在当前音量上加减若干级，并把结果同步到 DAC 与侧边音量条。
 *
 * 会被按键任务（非 LVGL 任务）调用，内部自己拿 LVGL 锁。
 *
 * @param delta 正数加、负数减（单位：级，1 级 ≈ 1dB）
 * @return 调整后的音量 0~100
 */
int volume_control_step(int delta);

/** @brief 直接设置音量（0~100），同样同步 DAC 与界面。 */
int volume_control_set(int level);
int volume_control_set_locked(int level);

/** @brief 当前音量 0~100。 */
int volume_control_get(void);

/* ------------------------------------------------------------------ */
/* 音量上下限（dB）：把 CS43131 的音量行程锁在 [min_db, max_db] 之间      */
/* ------------------------------------------------------------------ */

/** 最大音量默认 -12dB（留 12dB 的余量，避免满响削顶/爆音） */
#define VOLUME_DB_MAX_DEFAULT   (-12)
/** 最小音量默认 -60dB */
#define VOLUME_DB_MIN_DEFAULT   (-60)
/** 允许设置的范围（CS43131 每级 0.5dB，0xFF = -127.5dB） */
#define VOLUME_DB_MAX_LIMIT     0
#define VOLUME_DB_MIN_LIMIT     (-120)
/** 上下限之间至少留这么多 dB，否则行程太窄、每级会跳过好几档 */
#define VOLUME_DB_MIN_SPAN       6

/** @brief 当前最大音量（dB，<= 0）。 */
int volume_control_get_max_db(void);

/** @brief 设置最大音量（dB），返回实际生效值（已夹到合法范围并保证 > 最小音量）。 */
int volume_control_set_max_db(int db);

/** @brief 当前最小音量（dB，<= 0）。 */
int volume_control_get_min_db(void);

/** @brief 设置最小音量（dB），返回实际生效值。 */
int volume_control_set_min_db(int db);

/** @brief 当前音量等级换算成的 dB（0 级返回静音标志，见实现）。 */
int volume_control_level_to_db(int level);

/**
 * @brief 把当前音量写进 NVS（命名空间 "audio"、键 "vol"）
 *
 * 音量条收起时由 volume_ui 的隐藏回调调一次 —— 不每次按键都写，
 * 避免连按时把 flash 写穿。失败只打日志，不影响播放。
 *
 * @return ESP_OK 成功
 */
esp_err_t volume_control_save(void);

#ifdef __cplusplus
}
#endif
