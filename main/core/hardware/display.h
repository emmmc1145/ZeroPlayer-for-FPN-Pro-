/**
 * @file display.h
 * @brief CO5300 4 线 QSPI AMOLED（460x460）面板初始化封装
 *
 * 引脚取自 hw_pod_nano_s31_v1_开发者硬件说明.md（均为 GPIO 编号）：
 *   VCI_EN=44（高有效，必须最先拉高）| RESET=36 | CS=37 | SCK=38
 *   DATA0=39 | DATA1=40 | DATA2=42 | DATA3=43 | TE=35（撕裂同步信号）
 *
 * 屏幕特性：
 *   - 4 线 QSPI（命令走 32bit 单线、像素走 4 线），挂在 SPI2_HOST 上
 *   - RGB565，460x460，可见区相对显存有 X 偏移 10（GAP），每次设窗口都要带
 *   - 一帧 460*460*2 = 423,200 字节，QSPI 80MHz 下单帧传输约 10.6ms（帧率天花板）
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- 引脚定义（GPIO 编号） ---------------- */
#define DISPLAY_PIN_VCI_EN 44 /*!< 屏电源使能，高有效；上电必须先拉高再初始化 */
#define DISPLAY_PIN_RST    36 /*!< 屏复位，低有效 */
#define DISPLAY_PIN_CS     37 /*!< QSPI 片选 */
#define DISPLAY_PIN_SCK    38 /*!< QSPI 时钟 */
#define DISPLAY_PIN_D0     39 /*!< QSPI DATA0 */
#define DISPLAY_PIN_D1     40 /*!< QSPI DATA1 */
#define DISPLAY_PIN_D2     42 /*!< QSPI DATA2 */
#define DISPLAY_PIN_D3     43 /*!< QSPI DATA3 */
#define DISPLAY_PIN_TE     35 /*!< TE 撕裂同步信号（已接入，LVGL 使用 TE_SYNC 同步） */

/* ---------------- 屏幕参数 ---------------- */
#define DISPLAY_H_RES      460
#define DISPLAY_V_RES      460
#define DISPLAY_X_GAP      10 /*!< 可见区相对显存的水平偏移（硬件文档要求） */
#define DISPLAY_Y_GAP      0
#define DISPLAY_BIT_PER_PX 16

/**
 * QSPI 像素时钟。一帧 423KB，80MHz 下光传输约 10.6ms，
 * 这是本屏帧率的带宽天花板。硬件说明给出的参考值即 80MHz；
 * 注意：此前 40MHz 版本曾记录 80MHz 下偶发 1px 纯黑竖线（随对象宽度累积），
 * 现按需求启用 80MHz，并用 TE(GPIO35) 同步刷新；若再出现黑线，优先回退到 40MHz 排查。
 */
#define DISPLAY_QSPI_PCLK_HZ (80 * 1000 * 1000)

/** 默认亮度（0~255）。初始化先在亮度 0 时写满整屏，再恢复到这个值，避免白屏闪。 */
#define DISPLAY_DEFAULT_BRIGHTNESS 200

/**
 * @brief 初始化屏幕（电源使能 + QSPI 总线 + 面板 IO + 面板驱动 + 显示参数）
 *
 * @param flush_done_cb 像素传输完成回调（LVGL 用它通知 flush 结束；可为 NULL）
 * @param flush_done_ctx 回调用户上下文
 * @return ESP_OK 成功
 *
 * @note 结束后屏已 DISPON，但亮度为 0（初始化命令表里先写 0x51=0），
 *       调用方应画完首帧再调 display_set_brightness() 点亮。
 */
esp_err_t display_init(esp_lcd_panel_io_color_trans_done_cb_t flush_done_cb, void *flush_done_ctx);

/** @brief 取面板句柄（LVGL 的 flush 回调需要它来推像素） */
esp_lcd_panel_handle_t display_get_panel_handle(void);

/** @brief 取面板 IO 句柄（esp_lvgl_adapter 注册显示与传输完成回调需要） */
esp_lcd_panel_io_handle_t display_get_panel_io_handle(void);

/** @brief 设置亮度（0~255），内部下发 0x51 命令 */
uint8_t display_get_brightness(void);
esp_err_t display_set_brightness(uint8_t brightness);

#ifdef __cplusplus
}
#endif
