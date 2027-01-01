/**
 * 音量状态 + CS43131 硬件音量 + 侧边音量条
 *
 * 音量**只在 CS43131 里调**（PCM 音量寄存器 0x090001/0x090002），
 * espaudiocore 侧固定 0dB —— 两级音量串联会让"到底衰减了多少"没法推理，
 * 而且软件缩放还要逐样本乘，白烧 CPU。
 *
 * 寄存器语义（CS43131 数据手册）：0x00 = 0dB 满响，0xFF = -127.5dB，每级 0.5dB。
 *
 * 曲线按 dB 线性，行程由两个可配置的端点决定（NVS 里存着，设置页可调）：
 *   level 100 → max_db（默认 -12dB）    level 1 → min_db（默认 -60dB）
 * 两个端点之间线性铺 100 级，再折算成寄存器步进（reg ≈ -dB × 2）。
 * 0 级不写"最小音量"而是走 PCM_MUTE（0x090003 的 bit[1:0]），
 * 这样是真正的数字静音，不会残留底噪 —— 这一条照 night-player 的做法。
 *
 * 为什么要有 max_db：满响（0dB）在这套硬件上很容易削顶/爆音，留 12dB 余量
 * 既安全又不影响"听感上够响"（耳机灵敏度足够时 -12dB 已经很响）。
 */
#include "core/music/volume_control.h"

#include <stdbool.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "core/hardware/audio/audio_out.h"
#include "core/ui/lvgl_port.h"
#include "ui/quick_panel.h"
#include "ui/volume_ui.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "volume";

/* NVS 存档位置：namespace "audio"、key "vol"（0~100 的整数）、
   "vmax"/"vmin"（最大/最小音量，单位 dB，负数） */
#define VOLUME_NVS_NAMESPACE "audio"
#define VOLUME_NVS_KEY       "vol"
#define VOLUME_NVS_MAX_DB    "vmax"
#define VOLUME_NVS_MIN_DB    "vmin"

static int s_level = VOLUME_LEVEL_DEFAULT;
/* 音量行程：level 100 → s_max_db，level 1 → s_min_db，level 0 = PCM 静音。
   默认 -12 ~ -60dB：留 12dB 余量防削顶，最低 -60dB 已经几乎听不见。 */
static int s_max_db = VOLUME_DB_MAX_DEFAULT;
static int s_min_db = VOLUME_DB_MIN_DEFAULT;

/** 从 NVS 读音量；没有存档或值不合法就返回 -1，由调用方用默认值 */
static int volume_load_nvs(void)
{
    nvs_handle_t h;
    if (nvs_open(VOLUME_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return -1;
    }
    int32_t v = -1;
    const esp_err_t err = nvs_get_i32(h, VOLUME_NVS_KEY, &v);
    nvs_close(h);
    if (err != ESP_OK || v < VOLUME_LEVEL_MIN || v > VOLUME_LEVEL_MAX) {
        return -1;
    }
    return (int)v;
}

esp_err_t volume_control_save(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(VOLUME_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS 打开失败，音量 %d 没存下：%s", s_level, esp_err_to_name(err));
        return err;
    }
    err = nvs_set_i32(h, VOLUME_NVS_KEY, s_level);
    if (err == ESP_OK) {
        err = nvs_set_i32(h, VOLUME_NVS_MAX_DB, s_max_db);
    }
    if (err == ESP_OK) {
        err = nvs_set_i32(h, VOLUME_NVS_MIN_DB, s_min_db);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS 写入失败：%s", esp_err_to_name(err));
    }
    return err;
}

/** 从 NVS 读一个 dB 档位（最大/最小音量），没有存档返回 def */
static int volume_load_db(const char *key, int def)
{
    nvs_handle_t h;
    if (nvs_open(VOLUME_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return def;
    }
    int32_t v = 0;
    const esp_err_t err = nvs_get_i32(h, key, &v);
    nvs_close(h);
    if (err != ESP_OK || v > VOLUME_DB_MAX_LIMIT || v < VOLUME_DB_MIN_LIMIT) {
        return def;
    }
    return (int)v;
}

/**
 * @brief dB（<=0）→ CS43131 PCM 音量寄存器值。
 *
 * 寄存器语义：0x00 = 0dB 满响，每级 0.5dB 衰减，0xFF = -127.5dB。
 * 所以 reg ≈ -dB × 2，四舍五入。
 */
static uint8_t db_to_reg(int db)
{
    int reg = (int)(-(float)db * 2.0f + 0.5f);
    if (reg < 0) {
        reg = 0;
    }
    if (reg > 0xFF) {
        reg = 0xFF;
    }
    return (uint8_t)reg;
}

/** 把上下限拉回合法区间，并保证 max 比 min 至少高 VOLUME_DB_MIN_SPAN */
static void normalize_limits(void)
{
    if (s_max_db > VOLUME_DB_MAX_LIMIT) {
        s_max_db = VOLUME_DB_MAX_LIMIT;
    }
    if (s_min_db < VOLUME_DB_MIN_LIMIT) {
        s_min_db = VOLUME_DB_MIN_LIMIT;
    }
    /* 先夹 min，再夹 max：两条都满足后 max > min */
    if (s_min_db > s_max_db - VOLUME_DB_MIN_SPAN) {
        s_min_db = s_max_db - VOLUME_DB_MIN_SPAN;
    }
    if (s_max_db < s_min_db + VOLUME_DB_MIN_SPAN) {
        s_max_db = s_min_db + VOLUME_DB_MIN_SPAN;
    }
    if (s_min_db < VOLUME_DB_MIN_LIMIT) {
        s_min_db = VOLUME_DB_MIN_LIMIT;
        s_max_db = s_min_db + VOLUME_DB_MIN_SPAN;
    }
}

int volume_control_level_to_db(int level)
{
    if (level <= VOLUME_LEVEL_MIN) {
        return VOLUME_DB_MIN_LIMIT;   /* 0 级是 PCM 静音，这里只是显示用的下限 */
    }
    if (level > VOLUME_LEVEL_MAX) {
        level = VOLUME_LEVEL_MAX;
    }
    /* 1..100 级线性铺满 [min_db, max_db] */
    const int span = s_max_db - s_min_db;
    const int steps = VOLUME_LEVEL_MAX - 1;   /* 99 */
    const int num = span * (level - 1);
    return s_min_db + (num + steps / 2) / steps;
}

/* 0~100 的等级 → CS43131 音量寄存器值（0x00 = 0dB，0xFF = -127.5dB，0.5dB/级） */
static uint8_t level_to_reg(int level)
{
    if (level <= 0) {
        return 0xFF;                 /* 0 级：配合 mute 一起用，寄存器值只是兜底 */
    }
    return db_to_reg(volume_control_level_to_db(level));
}

/** 把等级写进 DAC：0 级用 PCM_MUTE 真静音，其它级别先解除静音再写音量 */
static TaskHandle_t usb_worker;
static atomic_int local_reg, usb_trim, usb_readback = -2;

static void usb_volume_worker(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        // Coalesce slider motion. No I2C transactions in USB or I2S callbacks.
        for (;;) {
            int base = atomic_load(&local_reg);
            int trim = atomic_load(&usb_trim);
            bool mute = base < 0 || trim < 0;
            int reg = mute ? 255 : base + trim;
            if (reg > 255) reg = 255;
            esp_err_t err = mute ? audio_out_set_mute(true) : ESP_OK;
            if (err == ESP_OK) err = audio_out_set_volume((uint8_t)reg);
            uint8_t actual = 0;
            if (err == ESP_OK) err = audio_out_get_volume(&actual);
            if (err == ESP_OK && actual != reg) err = ESP_FAIL;
            if (err == ESP_OK && !mute) err = audio_out_set_mute(false);
            if (err == ESP_OK) {
                atomic_store(&usb_readback, mute ? -1 : actual);
                break;
            }
            audio_out_set_mute(true);
            atomic_store(&usb_readback, -2);
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        }
    }
}

esp_err_t volume_control_usb_start(void)
{
    atomic_store(&local_reg, s_level ? level_to_reg(s_level) : -1);
    if (xTaskCreate(usb_volume_worker, "uac_vol", 3072, NULL, 5, &usb_worker) != pdPASS)
        return ESP_ERR_NO_MEM;
    xTaskNotifyGive(usb_worker);
    return ESP_OK;
}

void volume_control_usb_set(unsigned half_db, bool mute)
{
    atomic_store(&usb_trim, mute ? -1 : (int)half_db);
    xTaskNotifyGive(usb_worker);
}

int volume_control_usb_readback(void)
{
    return atomic_load(&usb_readback);
}

static void apply_to_dac(int level)
{
    if (usb_worker) {
        atomic_store(&local_reg, level > 0 ? level_to_reg(level) : -1);
        xTaskNotifyGive(usb_worker);
        return;
    }
    if (level <= 0) {
        audio_out_set_mute(true);
        return;
    }
    audio_out_set_mute(false);
    audio_out_set_volume(level_to_reg(level));
}

/* 内部使用：改硬件 + 弹条，调用方必须已持有 LVGL 锁 */
int volume_control_set_locked(int level)
{
    if (level < VOLUME_LEVEL_MIN) {
        level = VOLUME_LEVEL_MIN;
    }
    if (level > VOLUME_LEVEL_MAX) {
        level = VOLUME_LEVEL_MAX;
    }

    apply_to_dac(level);
    if (!quick_panel_update_volume(level)) volume_ui_show(level);

    if (level != s_level) {
        ESP_LOGI(TAG, "音量 %d（CS43131 reg 0x%02x%s）", level, level_to_reg(level),
                 level <= 0 ? "，PCM 静音" : "");
    }
    s_level = level;
    return s_level;
}

/** volume_ui 的隐藏回调是 void(void)，这里做一层薄包装把返回值丢掉 */
static void volume_save_on_hide(void)
{
    (void)volume_control_save();
}

esp_err_t volume_control_init(void)
{
    /* 音量条收起时落盘：只在"用户调过之后停手"的时候写一次，
       不每次按键都写，避免连按把 flash 写穿 */
    volume_ui_set_hide_cb(volume_save_on_hide);

    const int saved = volume_load_nvs();
    s_level = (saved >= 0) ? saved : VOLUME_LEVEL_DEFAULT;

    /* 上下限先于音量生效：音量折算成 dB 要用到这两个端点 */
    s_max_db = volume_load_db(VOLUME_NVS_MAX_DB, VOLUME_DB_MAX_DEFAULT);
    s_min_db = volume_load_db(VOLUME_NVS_MIN_DB, VOLUME_DB_MIN_DEFAULT);
    normalize_limits();
    apply_to_dac(s_level);

    /* 读回确认真的写进去了：CS43131 的 I²C 写失败是静默的，
       不读一次的话"音量键没反应"很难判断是驱动没写还是别的原因。 */
    uint8_t readback = 0;
    if (audio_out_get_volume(&readback) == ESP_OK) {
        ESP_LOGI(TAG, "音量 %d（%d dB，行程 %d ~ %d dB，%s，写入 reg 0x%02x，读回 0x%02x）",
                 s_level, volume_control_level_to_db(s_level), s_min_db, s_max_db,
                 (saved >= 0) ? "NVS 存档" : "首次开机默认值", level_to_reg(s_level), readback);
        if (readback != level_to_reg(s_level)) {
            ESP_LOGW(TAG, "读回与写入不一致：CS43131 音量寄存器可能没生效");
        }
    } else {
        ESP_LOGW(TAG, "音量 %d（reg 0x%02x），但读回失败", s_level, level_to_reg(s_level));
    }
    return ESP_OK;
}

int volume_control_step(int delta)
{
    int next = s_level + delta;

    /* 按键任务上下文：改 UI 必须持 LVGL 锁 */
    if (lvgl_port_lock(100)) {
        int v = volume_control_set_locked(next);
        lvgl_port_unlock();
        return v;
    }
    /* 拿不到锁（LVGL 正在长刷新）时至少把硬件改了，界面下次按再补 */
    s_level = next < VOLUME_LEVEL_MIN ? VOLUME_LEVEL_MIN
             : (next > VOLUME_LEVEL_MAX ? VOLUME_LEVEL_MAX : next);
    apply_to_dac(s_level);
    return s_level;
}

int volume_control_set(int level)
{
    if (lvgl_port_lock(100)) {
        int v = volume_control_set_locked(level);
        lvgl_port_unlock();
        return v;
    }
    s_level = level < VOLUME_LEVEL_MIN ? VOLUME_LEVEL_MIN
             : (level > VOLUME_LEVEL_MAX ? VOLUME_LEVEL_MAX : level);
    apply_to_dac(s_level);
    return s_level;
}

int volume_control_get(void)
{
    return s_level;
}

int volume_control_get_max_db(void)
{
    return s_max_db;
}

int volume_control_get_min_db(void)
{
    return s_min_db;
}

/** 改完端点后必须重新算一遍 DAC：同一等级对应的 dB 变了 */
static void reapply_after_limit_change(void)
{
    apply_to_dac(s_level);
    ESP_LOGI(TAG, "音量行程改为 %d ~ %d dB：%d 级 = %d dB（reg 0x%02x%s）", s_min_db, s_max_db,
             s_level, volume_control_level_to_db(s_level), level_to_reg(s_level),
             s_level <= 0 ? "，PCM 静音" : "");
}

int volume_control_set_max_db(int db)
{
    const int before = s_max_db;
    if (db > VOLUME_DB_MAX_LIMIT) {
        db = VOLUME_DB_MAX_LIMIT;
    }
    s_max_db = db;
    normalize_limits();
    if (s_max_db != before) {
        reapply_after_limit_change();
    }
    return s_max_db;
}

int volume_control_set_min_db(int db)
{
    const int before = s_min_db;
    if (db < VOLUME_DB_MIN_LIMIT) {
        db = VOLUME_DB_MIN_LIMIT;
    }
    s_min_db = db;
    normalize_limits();
    if (s_min_db != before) {
        reapply_after_limit_change();
    }
    return s_min_db;
}
