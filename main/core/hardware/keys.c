/**
 * 物理按键：GPIO61（下键）+ AXP2101 电源键（上键）
 *
 * 上键没有接到主控 GPIO，只能读 PMU 的中断状态寄存器（0x49 = IRQ_ST1）：
 *   bit3 短按 / bit2 长按 / bit1 按下沿 / bit0 松开沿，RW1C（写 1 清）。
 * 这里不开 GPIO49 中断，改成 50ms 轮询 —— 状态位是锁存的，轮询不会丢事件，
 * 而且省掉 gpio_install_isr_service 与触摸驱动抢 ISR 服务的麻烦。
 */
#include "core/hardware/keys.h"

#include <stdatomic.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "keys";

/* ---- AXP2101 寄存器（只用到电源键相关这几个）---- */
#define AXP_REG_IRQ_EN1     0x41   /* 中断使能：插拔 / 电源键 */
#define AXP_REG_IRQ_ST0     0x48   /* 中断状态 0（RW1C） */
#define AXP_REG_IRQ_EN0     0x40
#define AXP_REG_POWER_TIMING 0x27
#define AXP_OFF_MASK         0x0c
#define AXP_OFF_8S           0x08
#define AXP_REG_IRQ_EN2     0x42

#define AXP_IRQ_KEY_SHORT   (1u << 3)
#define AXP_IRQ_KEY_LONG    (1u << 2)
#define AXP_IRQ_KEY_DOWN    (1u << 1)
#define AXP_IRQ_KEY_UP      (1u << 0)

/* ---- 轮询节奏 ---- */
#define KEY_POLL_MS         20     /* GPIO61 采样周期 */
#define KEY_DEBOUNCE_CNT    3      /* 连续 3 次(60ms)电平稳定才算数，滤掉机械抖动 */
#define KEY_LONG_PRESS_MS   600    /* 按住超过这个时长进入"连发"模式 */
#define KEY_REPEAT_MS       120    /* 连发间隔 */

static i2c_master_dev_handle_t s_pmu = NULL;
static key_event_cb_t s_cb = NULL;
static TaskHandle_t s_task = NULL;
static atomic_bool s_watch;
static atomic_bool s_save_pending;

void keys_watch_upper_hold(bool watch)
{
    atomic_store(&s_save_pending, false);
    atomic_store(&s_watch, watch);
}

bool keys_take_upper_hold(void)
{
    return atomic_exchange(&s_save_pending, false);
}

/* ------------------------------------------------------------------ */
/* PMU（AXP2101）寄存器读写                                            */
/* ------------------------------------------------------------------ */

static esp_err_t axp_write_reg(uint8_t reg, uint8_t val)
{
    if (s_pmu == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_pmu, buf, sizeof(buf), 100);
}

static esp_err_t axp_read_regs(uint8_t reg, uint8_t *out, size_t len)
{
    if (s_pmu == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return i2c_master_transmit_receive(s_pmu, &reg, 1, out, len, 100);
}

int keys_battery_percent(void)
{
    uint8_t status, percent;
    if (axp_read_regs(0x00, &status, 1) != ESP_OK || !(status & 0x08) ||
        axp_read_regs(0xA4, &percent, 1) != ESP_OK || percent > 100) return -1;
    return percent;
}

/* 读 0x48~0x4A 三个状态字节并清除（写回原值 = RW1C 清全部事件） */
static esp_err_t axp_take_irq_status(uint8_t st[3])
{
    esp_err_t err = axp_read_regs(AXP_REG_IRQ_ST0, st, 3);
    if (err != ESP_OK) {
        return err;
    }
    /* 三个寄存器逐个写回原值清除；任何一个失败都不影响后续轮询 */
    for (int i = 0; i < 3; i++) {
        if (st[i] != 0) {
            axp_write_reg((uint8_t)(AXP_REG_IRQ_ST0 + i), st[i]);
        }
    }
    return ESP_OK;
}

/* 只使能电源键的四类中断（电量计/插拔/充电的状态位留在寄存器里不用） */
static esp_err_t pmu_key_setup(i2c_master_bus_handle_t bus)
{
    if (bus == NULL) {
        ESP_LOGW(TAG, "没有 I²C0 总线，上键（电源键）不可用");
        return ESP_ERR_INVALID_ARG;
    }

    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = KEY_PMU_ADDR,
        .scl_speed_hz = 400 * 1000,   /* 与总线同速 */
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &s_pmu);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "AXP2101 挂总线失败（%s），上键不可用", esp_err_to_name(err));
        s_pmu = NULL;
        return err;
    }

    uint8_t id[2] = {0};
    /* 0x03 = chip ID，AXP2101 返回 0x4A */
    if (axp_read_regs(0x03, id, 1) == ESP_OK) {
        ESP_LOGI(TAG, "AXP2101 芯片 ID = 0x%02x", id[0]);
    }

    axp_write_reg(AXP_REG_IRQ_EN0, 0x00);
    axp_write_reg(AXP_REG_IRQ_EN2, 0x00);
    axp_write_reg(AXP_REG_IRQ_EN1,
                  AXP_IRQ_KEY_SHORT | AXP_IRQ_KEY_LONG | AXP_IRQ_KEY_DOWN | AXP_IRQ_KEY_UP);

    /* 使能前可能已经积压了状态位，先清一次，否则 0x49 会一直挂着旧事件 */
    uint8_t st[3] = {0};
    axp_take_irq_status(st);

    ESP_LOGI(TAG, "电源键中断已使能（短按/长按/按下/松开），地址 0x%02x", KEY_PMU_ADDR);
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/* 轮询任务                                                            */
/* ------------------------------------------------------------------ */

static void track_upper_hold(uint8_t status, int64_t now)
{
    static bool ready;
    static bool restore;
    static uint8_t previous;
    static int64_t start;
    static bool fired;
    bool watching = atomic_load(&s_watch);
    if (watching && ready && start && !fired && now - start >= KEY_UP_SAVE_MS * 1000LL) {
        fired = true;
        atomic_store(&s_save_pending, true);
    }
    if (status & (AXP_IRQ_KEY_UP | AXP_IRQ_KEY_SHORT)) {
        start = 0;
        fired = false;
    }
    if (!watching) {
        ready = false;
        if (restore && !start && axp_write_reg(AXP_REG_POWER_TIMING, previous) == ESP_OK) {
            restore = false;
        }
        return;
    }
    if (!ready) {
        if (!restore) {
            if (axp_read_regs(AXP_REG_POWER_TIMING, &previous, 1) != ESP_OK) return;
            if ((previous & AXP_OFF_MASK) < AXP_OFF_8S) {
                uint8_t timing = (previous & ~AXP_OFF_MASK) | AXP_OFF_8S;
                if (axp_write_reg(AXP_REG_POWER_TIMING, timing) != ESP_OK) return;
                restore = true;
            }
        }
        uint8_t timing;
        if (axp_read_regs(AXP_REG_POWER_TIMING, &timing, 1) != ESP_OK ||
            (timing & AXP_OFF_MASK) < AXP_OFF_8S) return;
        ESP_LOGI(TAG, "上键保存已就绪，电源键时序 0x%02x", timing);
        ready = true;
        fired = start != 0;
    }
    if ((status & AXP_IRQ_KEY_DOWN) && !(status & (AXP_IRQ_KEY_UP | AXP_IRQ_KEY_SHORT))) {
        start = now;
        fired = false;
    }
}

static void keys_task(void *arg)
{
    (void)arg;

    /* GPIO61：输入 + 内部上拉，低有效 */
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << KEY_PIN_DOWN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));

    int stable = 1;            /* 上一稳定电平（1 = 松开） */
    int same_cnt = 0;
    bool pressed = false;
    int64_t press_start_us = 0;
    int64_t last_repeat_us = 0;

    while (true) {
        /* ---- 1. GPIO61 消抖 + 短按/长按连发 ---- */
        int raw = gpio_get_level(KEY_PIN_DOWN) ? 1 : 0;
        if (raw == stable) {
            same_cnt = 0;
        } else if (++same_cnt >= KEY_DEBOUNCE_CNT) {
            stable = raw;
            same_cnt = 0;
            int64_t now = esp_timer_get_time();
            if (stable == 0) {                 /* 按下 */
                pressed = true;
                press_start_us = now;
                last_repeat_us = now;
                if (s_cb) {
                    s_cb(KEY_EVENT_VOL_DOWN);
                }
            } else {                           /* 松开 */
                pressed = false;
            }
        }

        if (pressed) {
            int64_t now = esp_timer_get_time();
            if (now - press_start_us >= (int64_t)KEY_LONG_PRESS_MS * 1000 &&
                now - last_repeat_us >= (int64_t)KEY_REPEAT_MS * 1000) {
                last_repeat_us = now;
                if (s_cb) {
                    s_cb(KEY_EVENT_VOL_DOWN_FAST);
                }
            }
        }

        /* ---- 2. PMU 电源键（上键）：读锁存的短按事件 ---- */
        if (s_pmu != NULL) {
            uint8_t st[3] = {0};
            if (axp_take_irq_status(st) == ESP_OK) {
                track_upper_hold(st[1], esp_timer_get_time());
                if (st[1] & AXP_IRQ_KEY_SHORT) {
                    if (s_cb) {
                        s_cb(KEY_EVENT_VOL_UP);
                    }
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(KEY_POLL_MS));
    }
}

esp_err_t keys_init(i2c_master_bus_handle_t i2c_bus, key_event_cb_t cb)
{
    s_cb = cb;
    (void)pmu_key_setup(i2c_bus);   /* 失败不致命：下键仍然可用 */

    /* 按键回调会去动 LVGL（音量条），跟 UI 同绑 CPU0，省一次跨核唤醒 */
    if (xTaskCreatePinnedToCore(keys_task, "keys", 3072, NULL, 4, &s_task, 0) != pdPASS) {
        ESP_LOGE(TAG, "创建按键任务失败");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "按键任务已启动（下键 GPIO%d，上键 AXP2101 电源键）", (int)KEY_PIN_DOWN);
    return ESP_OK;
}
