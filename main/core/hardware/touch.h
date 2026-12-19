#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"
#include "esp_lcd_touch.h"

#ifdef __cplusplus
extern "C" {
#endif

/* I²C0 引脚（硬件说明 §4 / §2）
 *   SDA = GPIO48、SCL = GPIO47、400 kHz
 * 这条总线上还挂着 AXP2101（0x34）、PCF85063（0x51）、QMI8658（0x6B），
 * 所以总线句柄对外公开（touch_get_i2c_bus），PMU 电源键模块挂在同一条总线上。 */
#define TOUCH_PIN_SDA       GPIO_NUM_48
#define TOUCH_PIN_SCL       GPIO_NUM_47
#define TOUCH_PIN_INT       GPIO_NUM_45
#define TOUCH_PIN_RST       GPIO_NUM_46
#define TOUCH_I2C_FREQ_HZ   (400 * 1000)

/**
 * @brief 建 I²C0 总线并初始化 CST820 触摸控制器。
 *
 * 内部含约 400ms 的复位等待（RST 低 200ms + 高 200ms），因此在 app_main 里
 * 调用会拖慢开机画面，建议放在首帧显示之后再调。
 *
 * @return ESP_OK 成功；其余为失败原因（总线建不起来 / 控制器无应答）。
 */
esp_err_t touch_init(void);

/** @brief 触摸控制器句柄，未就绪时为 NULL。 */
esp_lcd_touch_handle_t touch_get_handle(void);

/** @brief I²C0 总线句柄（PMU 等共享同一条总线的设备使用），未初始化时为 NULL。 */
i2c_master_bus_handle_t touch_get_i2c_bus(void);

#ifdef __cplusplus
}
#endif
