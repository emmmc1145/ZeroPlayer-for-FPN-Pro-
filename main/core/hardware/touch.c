/**
 * CST820 触摸控制器 + I²C0 总线
 *
 * 移植自 night-player 项目 main/core/hardware/touch.c，裁掉了异步初始化任务、
 * 触摸测试点、左手模式等本项目暂时用不到的东西，只保留"建总线 → 建面板 IO →
 * 建触摸设备"三步。
 */
#include "core/hardware/touch.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "esp_lcd_touch_cst820.h"

static const char *TAG = "touch";

/* I²C0 总线句柄：PMU 电源键等设备复用（见 touch_get_i2c_bus 的注释） */
static i2c_master_bus_handle_t s_i2c_bus = NULL;
static esp_lcd_touch_handle_t s_tp = NULL;

esp_err_t touch_init(void)
{
    if (s_tp != NULL) {
        return ESP_OK;
    }

    /* ---- 1. I²C0 总线（IDF 6.x 新驱动：先建总线句柄，再按地址挂设备）---- */
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = TOUCH_PIN_SDA,
        .scl_io_num = TOUCH_PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags = {
            .enable_internal_pullup = 1,   /* 板上另有 4.7k 外部上拉 */
        },
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_i2c_bus), TAG, "建立 I²C0 总线失败");
    ESP_LOGI(TAG, "I²C0 就绪：SDA=%d SCL=%d %d kHz",
             (int)TOUCH_PIN_SDA, (int)TOUCH_PIN_SCL, TOUCH_I2C_FREQ_HZ / 1000);

    /* 扫一遍总线，方便排查硬件焊接问题。只扫 0x01~0x77：
     * 0x78~0x7F 是 I²C 规范保留段（1111_0xx 10-bit 前缀 / 1111_1xx 保留），
     * 本板实测 0x7E 会假应答（某颗芯片对保留地址的 ACK），扫进去只会误导。 */
    uint8_t found = 0;
    for (uint8_t addr = 1; addr < 0x78; addr++) {
        if (i2c_master_probe(s_i2c_bus, addr, 50) == ESP_OK) {
            ESP_LOGI(TAG, "  总线设备 0x%02x", addr);
            found++;
        }
    }
    ESP_LOGI(TAG, "I²C0 扫描完成，共 %u 个设备", (unsigned)found);

    /* ---- 2. 面板 IO（把 I²C 总线包成 esp_lcd 的 io 句柄给触摸驱动用）---- */
    esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_CST820_CONFIG();
    /* ⚠ IDF 6.1 起 i2c_master_bus_add_device() 硬校验 scl_speed_hz > 0，
     * 而 5.x 时代的触摸宏里没有这个字段（展开后为 0）→ 直接 ESP_ERR_INVALID_ARG。
     * 必须在调用点补上，且要和总线同速。 */
    io_cfg.scl_speed_hz = TOUCH_I2C_FREQ_HZ;

    esp_lcd_panel_io_handle_t tp_io = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(s_i2c_bus, &io_cfg, &tp_io),
                        TAG, "建立触摸面板 IO 失败");

    /* ---- 3. CST820 设备 ---- */
    const esp_lcd_touch_config_t tp_cfg = {
        /* CST820 输出已经是 460×460 逻辑坐标（硬件说明 §4），x_max/y_max 只影响镜像计算 */
        .x_max = 460 - 1,
        .y_max = 460 - 1,
        .rst_gpio_num = TOUCH_PIN_RST,
        .int_gpio_num = TOUCH_PIN_INT,
        .levels = {
            .reset = 0,       /* RST 低有效 */
            .interrupt = 0,   /* INT 低有效（不用中断，LVGL 轮询读取） */
        },
        .flags = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_cst820(tp_io, &tp_cfg, &s_tp),
                        TAG, "CST820 初始化失败");

    ESP_LOGI(TAG, "CST820 就绪（I²C0 0x15，INT=%d RST=%d，%dx%d）",
             (int)TOUCH_PIN_INT, (int)TOUCH_PIN_RST, 460, 460);
    return ESP_OK;
}

esp_lcd_touch_handle_t touch_get_handle(void)
{
    return s_tp;
}

i2c_master_bus_handle_t touch_get_i2c_bus(void)
{
    return s_i2c_bus;
}
