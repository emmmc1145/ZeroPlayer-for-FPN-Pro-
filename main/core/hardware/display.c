/**
 * @file display.c
 * @brief CO5300 QSPI AMOLED 初始化
 *
 * 参考 night-player-fake-pod-nano-master 的 core/hardware/display.c，
 * 精简到"只负责把屏点亮"这一件事：
 *   1. 拉高 VCI_EN（屏电源），等 120ms 让屏上电稳定
 *   2. 初始化 SPI2 的 4 线 QSPI 总线
 *   3. 建面板 IO（32bit 命令 + 4 线像素）与 CO5300 面板对象
 *   4. reset → init（下发厂商命令表）→ set_gap(10,0) → DISPON
 *
 * 亮度策略沿用参考项目的"全黑启动"：初始化命令表最后把亮度写成 0，
 * 等上层画完第一帧再 display_set_brightness() 点亮，避免点亮瞬间白屏。
 */
#include "core/hardware/display.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_qspi_amoled.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "display";

/* 屏挂在 SPI2 上（IDF 里 LCD_HOST 就是 SPI2_HOST） */
#define LCD_HOST SPI2_HOST

static esp_lcd_panel_handle_t s_panel = NULL;
static esp_lcd_panel_io_handle_t s_io = NULL;

/**
 * CO5300 初始化命令表（AM200Q460460LK 460x460 模组实测可用的一组）
 *
 * 说明：
 *   - 驱动内部已经先发过 MADCTL(0x36) 与 COLMOD(0x3A)=0x55，
 *     这里不要再发这两条，否则日志会出现
 *     "The 36h command has been used and will be overwritten ..." 警告
 *   - 每条数据的指针必须常驻有效（下面用文件作用域的复合字面量，静态存储期）
 *   - 0x11（SLEEP OUT）后面要给 120ms 让内部电源稳定
 *   - 0x51 = 0 是"亮度全黑"，最后一条 0x58 是 HBM/正常模式的亮度值
 */
static const qspi_amoled_lcd_init_cmd_t s_init_cmds[] = {
    /* cmd, data, data_bytes, delay_ms */
    {0xFE, (const uint8_t[]){0x00}, 1, 0},                              /* 进入命令页 0 */
    {0x11, NULL, 0, 120},                                               /* SLEEP OUT，等 120ms */
    {0xFE, (const uint8_t[]){0x00}, 1, 0},                              /* 再次选命令页 0（0x11 后确保命令页） */
    {0x35, (const uint8_t[]){0x00}, 1, 0},                              /* 打开 TE 撕裂同步输出 */
    {0xC4, (const uint8_t[]){0x80}, 1, 0},                              /* SPI/QSPI 模式设定 */
    {0x53, (const uint8_t[]){0x20}, 1, 0},                              /* 显示控制 1（BCTRL 等） */
    {0x63, (const uint8_t[]){0xFF}, 1, 0},                              /* HBM 亮度增益 */
    {0x36, (const uint8_t[]){0x00}, 1, 0}, /* RGB after sleep out */
    {0x3A, (const uint8_t[]){0x55}, 1, 0}, /* RGB565 */
    {0x2A, (const uint8_t[]){0x00, 0x0A, 0x01, 0xD5}, 4, 0}, /* X 10..469 */
    {0x2B, (const uint8_t[]){0x00, 0x00, 0x01, 0xCB}, 4, 0}, /* Y 0..459 */
    {0x51, (const uint8_t[]){0x00}, 1, 0},                              /* 亮度 0（全黑启动） */
    {0x29, NULL, 0, 0},                                                 /* DISPON */
    {0x58, (const uint8_t[]){0x07}, 1, 10},                             /* 正常模式亮度档位 */
};

esp_err_t display_init(esp_lcd_panel_io_color_trans_done_cb_t flush_done_cb, void *flush_done_ctx)
{
    ESP_RETURN_ON_FALSE(s_panel == NULL, ESP_ERR_INVALID_STATE, TAG, "display 已初始化");

    /* ---------- 1. 屏电源使能：先拉低 10ms 复位电源状态，再拉高等 120ms ---------- */
    gpio_config_t io_conf = {
        .pin_bit_mask = 1ULL << DISPLAY_PIN_VCI_EN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io_conf), TAG, "配置 VCI_EN(GPIO%d) 失败", DISPLAY_PIN_VCI_EN);

    gpio_set_level(DISPLAY_PIN_VCI_EN, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(DISPLAY_PIN_VCI_EN, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    /* ---------- 2. 4 线 QSPI 总线 ---------- */
    spi_bus_config_t buscfg = QSPI_AMOLED_PANEL_BUS_QSPI_CONFIG(
        DISPLAY_PIN_SCK, DISPLAY_PIN_D0, DISPLAY_PIN_D1, DISPLAY_PIN_D2, DISPLAY_PIN_D3,
        DISPLAY_H_RES * DISPLAY_V_RES * DISPLAY_BIT_PER_PX / 8);
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO), TAG,
                        "SPI2 总线初始化失败");

    /* ---------- 3. 面板 IO：命令 32bit（QSPI 命令带指令位），像素 4 线 ---------- */
    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config =
        QSPI_AMOLED_PANEL_IO_QSPI_CONFIG(DISPLAY_PIN_CS, flush_done_cb, flush_done_ctx);
    io_config.pclk_hz = DISPLAY_QSPI_PCLK_HZ; /* 按硬件参考值启用 80MHz，理由见 display.h */
    /* 绘制缓冲放在 PSRAM 时，让 SPI 直接拿 PSRAM 当 DMA 缓冲，
     * 不再往内部 RAM 申请等大的临时缓冲（S31 走 MSPI+GDMA，SOC_PSRAM_DMA_CAPABLE=1）。
     * 代价：PSRAM 带宽要够，所以刷新率上限比内部 RAM 略低。 */
    io_config.flags.psram_dma_direct = 1;
    ESP_RETURN_ON_ERROR(
        esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &io_handle), TAG,
        "创建 QSPI 面板 IO 失败");
    s_io = io_handle;

    /* ---------- 4. 面板对象 ---------- */
    qspi_amoled_vendor_config_t vendor_config = {
        .init_cmds = s_init_cmds,
        .init_cmds_size = sizeof(s_init_cmds) / sizeof(s_init_cmds[0]),
        .flags = {
            .use_qspi_interface = 1, /* 必须置 1：像素走 4 线 QSPI 而不是单线 SPI */
        },
    };
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = DISPLAY_PIN_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB, /* 面板是 RGB 顺序，发 BGR 会红蓝互换 */
        .bits_per_pixel = DISPLAY_BIT_PER_PX,
        .vendor_config = &vendor_config,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_qspi_amoled(io_handle, &panel_config, &s_panel), TAG,
                        "创建 CO5300 面板失败");

    /* ---------- 5. 复位 → 初始化 → 窗口偏移 → 开显示 ---------- */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "面板复位失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "面板初始化失败");
    /* 可见区相对显存偏移 X=10：驱动内部每次设窗口都会加上这个值 */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel, DISPLAY_X_GAP, DISPLAY_Y_GAP), TAG,
                        "设置显存偏移失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "打开显示失败");

    ESP_LOGI(TAG, "CO5300 %dx%d 就绪（QSPI %dMHz，偏移 X=%d）", DISPLAY_H_RES, DISPLAY_V_RES,
             DISPLAY_QSPI_PCLK_HZ / 1000000, DISPLAY_X_GAP);
    return ESP_OK;
}

esp_lcd_panel_handle_t display_get_panel_handle(void)
{
    return s_panel;
}

esp_lcd_panel_io_handle_t display_get_panel_io_handle(void)
{
    return s_io;
}

static uint8_t s_brightness;

uint8_t display_get_brightness(void)
{
    return s_brightness;
}

esp_err_t display_set_brightness(uint8_t brightness)
{
    ESP_RETURN_ON_FALSE(s_panel != NULL, ESP_ERR_INVALID_STATE, TAG, "display 未初始化");
    esp_err_t result = panel_qspi_amoled_set_brightness(s_panel, brightness);
    if (result == ESP_OK) s_brightness = brightness;
    return result;
}
