#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 两个物理按键（硬件说明 §5）
 *   上键 = AXP2101 的电源键（PWRON），主控没有独立 GPIO，只能通过 PMU 的
 *          中断状态寄存器读到"短按/长按"事件（I²C0 地址 0x34，IRQ 脚 GPIO49）。
 *   下键 = GPIO61 独立按键，低电平按下，需要软件消抖。
 */
#define KEY_PIN_DOWN        GPIO_NUM_61
#define KEY_PMU_ADDR        0x34
#define KEY_PMU_INT_GPIO    GPIO_NUM_49

/** 按键事件 */
typedef enum {
    KEY_EVENT_VOL_UP = 0,   /* 上键（电源键）短按 */
    KEY_EVENT_VOL_DOWN,     /* 下键（GPIO61）短按 */
    KEY_EVENT_VOL_DOWN_FAST,/* 下键长按连发 */
} key_event_t;

typedef void (*key_event_cb_t)(key_event_t ev);

#define KEY_UP_SAVE_MS 5000
void keys_watch_upper_hold(bool watch);
bool keys_take_upper_hold(void);

/**
 * @brief 初始化按键（需要已建好的 I²C0 总线句柄，PMU 挂在这条总线上）。
 *
 * @param i2c_bus  触摸模块建好的 I²C0 总线（可为 NULL，则只用 GPIO61）
 * @param cb       事件回调，**在按键任务上下文调用**，不得阻塞
 */
int keys_battery_percent(void);
esp_err_t keys_init(i2c_master_bus_handle_t i2c_bus, key_event_cb_t cb);

#ifdef __cplusplus
}
#endif
