/**
 * @file main.c
 * @brief ESP32-S31 + LVGL 8.4.0 基础显示 + SD 卡示例
 *
 * 初始化顺序（不能颠倒）：
 *   1. display_init()   屏电源 → QSPI 总线 → 面板 → 显存偏移 → DISPON（此时亮度 0，全黑）
 *   2. lvgl_port_init() LVGL 初始化 + 绘制缓冲 + flush 回调 + 刷新任务
 *   3. 持锁画首帧 → lv_refr_now() 把整屏写完 → 最后才 display_set_brightness() 点亮
 *   4. sd_card_init()   SDMMC 4-bit 挂载 FATFS（放在首帧之后，
 *                       卡的识别/挂载要几百毫秒，不能挡住开机画面）
 *   5. font_ttf_init()  从 /sdcard/fonts 挑 .ttf，用 FreeType 建 24px 字体，
 *                       成功后切到字形演示页（同样放在首帧之后）
 *
 * 为什么亮度要放在最后：屏上电时显存内容是随机/残留的，先点亮会先闪一帧白屏。
 * 参考项目（night-player）也是这个"全黑启动"策略。
 */
#include <stdio.h>

#include "core/hardware/audio/audio_out.h"
#include "core/hardware/display.h"
#include "core/hardware/keys.h"
#include "core/hardware/board_clock.h"
#include "core/hardware/sd_card.h"
#include "core/hardware/usb_disk.h"
#include "core/hardware/usb_audio.h"
#include "core/network/online_login.h"
#include "core/hardware/touch.h"
#include "core/music/cover_art.h"
#include "core/ui/lyrics_style.h"
#include "core/music/music_player.h"
#include "core/music/volume_control.h"
#include "core/music/local_eq.h"
#include "nvs.h"
#include "core/ui/font_ttf.h"
#include "core/ui/lvgl_port.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "core/network/bt_music.h"
#include "core/network/wireless_mode.h"
#include "app_settings.h"
#include "core/network/wifi_mgr.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "sdkconfig.h"
#include "ui/app_ui.h"
#include "ui/list_ui.h"
#include "ui/lyrics_ui.h"
#include "ui/online_ui.h"
#include "ui/scan_ui.h"
#include "ui/settings_volume_ui.h"
#include "ui/menu_ui.h"
#include "ui/menu_list_ui.h"
#include "ui/player_ui.h"
#include "ui/reader_ui.h"
#include "ui/settings_ui.h"

static const char *TAG = "app";

/** 临时自测：开机 8 秒后自动进歌词页（没有手指按屏幕时用来抓日志），验证完改成 0 */
#define LYRICS_SELFTEST 0
#define MENU_SELFTEST 0
/* 临时自测：开机 8 秒打开扫描音乐页，12 秒跑一次扫描并导出封面 */
#define SCAN_SELFTEST 0
#define VOL_SELFTEST 0

/* 临时自测：开机 6 秒自动打开歌曲列表页，700ms 后跑滚动基准（量帧率用） */
#define LIST_SELFTEST 0

/* 临时：开机 15 秒自动投递"播放第 2 首"，用来验证命令队列链路 */
#define PLAY_SELFTEST 0

/* 临时自测：开机 6 秒后每 150ms 连点一次"播放顺序"，共 24 次。
 * 每次点击都会弹一条提示条，第 2 次就会踩到 toast 定时器的 use-after-free。 */
#define ORDER_SELFTEST 0

/* 临时自测：在线音乐页"开 → 搜 → 播 → 关 → 再开"，验证在线页崩溃是否还在 */
#define ONLINE_SELFTEST 0
#if ONLINE_SELFTEST
#endif

/* 临时自测：核一遍新导航——网格→播放设置→回网格；左滑菜单→音乐扫描→回左滑菜单 */
#define NAV_SELFTEST 0

/* 诊断自测：连续切歌（每 500ms 投递一次下一首，共 20 次），默认关 */
#define RAPID_SELFTEST 0

#if NAV_SELFTEST
static void st_nav_grid_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：打开网格菜单");
    menu_ui_show();
}

static void st_nav_play_settings_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：网格 → 播放设置");
    settings_ui_show_from(false);
}

static void st_nav_play_settings_exit_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：退出播放设置（应回网格菜单）");
    settings_ui_hide();
}

static void st_nav_grid_exit_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：退出网格菜单");
    menu_ui_hide();
}

static void st_nav_list_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：打开左滑菜单");
    menu_list_ui_show();
}

static void st_nav_scan_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：左滑菜单 → 音乐扫描");
    scan_ui_show_from(true);
}

static void st_nav_scan_exit_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：退出音乐扫描（应回左滑菜单）");
    scan_ui_hide();
}

static void st_nav_list_exit_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：退出左滑菜单");
    menu_list_ui_hide();
}
#endif

#if ONLINE_SELFTEST
static void st_online_open_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：打开在线音乐页");
    online_ui_show();
}

static void st_online_search_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：在线搜索 jay");
    online_ui_debug_search("jay");
}

static void st_online_play_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    if (wifi_mgr_has_credentials()) {
        for (int i = 0; i < 3; ++i) {
            esp_err_t result = wifi_mgr_connect();
            ESP_LOGI(TAG, "自测：重复连接 %d %s", i, esp_err_to_name(result));
        }
    }
}

static void st_online_close_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：关闭在线音乐页");
    online_ui_hide();
}

static void st_online_reopen_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：再次打开在线音乐页");
    online_ui_show();
}

static void st_online_close2_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：在线自测结束，关闭页面");
    online_ui_hide();
    ESP_LOGI(TAG, "自测：结束时内部余 %u B",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}
#endif

#if ORDER_SELFTEST
static int s_order_left = 24;

static void selftest_order_tick_cb(lv_timer_t *t)
{
    if (s_order_left-- <= 0) {
        lv_timer_delete(t);
        ESP_LOGI(TAG, "自测：连点播放顺序结束（内部余 %u B）",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        return;
    }
    music_order_t m = music_player_cycle_order();
    player_ui_set_order(m);
    music_player_test_toast("播放顺序：自测");
}

static void selftest_order_start_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：开始连点播放顺序");
    lv_timer_create(selftest_order_tick_cb, 150, NULL);
}
#endif

#if PLAY_SELFTEST
static void selftest_play_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：投递播放第 2 首");
    music_player_post_play(2);
}
#endif

#if LIST_SELFTEST
/* 模拟网格菜单点"本地音乐"：先建菜单屏，再删掉当前屏并立刻开列表页，
   用来验证 8.4 下"删活动屏 + lv_scr_load"的组合不再崩（coredump 栈里那次） */
static void selftest_open_list_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：删除当前屏幕并开列表页");
    lv_obj_t *scr = lv_scr_act();
    if (scr != NULL) {
        lv_obj_delete(scr);
    }
    list_ui_show(NULL);
    ESP_LOGI(TAG, "自测：列表页已打开（内部余 %u B）",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

static void selftest_open_list2_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI(TAG, "自测：打开网格菜单");
    menu_ui_show();
    lv_timer_create(selftest_open_list_cb, 1500, NULL);
}
#endif

#if VOL_SELFTEST
/* 注意：这个回调跑在 LVGL 任务里、已经持着锁，
 * volume_control_set() 内部还要再拿一次（非递归），会走"拿不到锁"的兜底分支、
 * 连音量条都不弹。所以要另起一个任务，模拟真实的按键上下文。 */
static void selftest_vol_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_LOGI("app", "自测：把音量设成 30（条子 1.6 秒后收起时应落盘）");
    volume_control_set(30);
    vTaskDelete(NULL);
}

static void selftest_vol_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    xTaskCreate(selftest_vol_task, "vol_test", 3072, NULL, 4, NULL);
}
#endif

#if RAPID_SELFTEST
static int s_rapid_left = 20;
static void selftest_rapid_cb(lv_timer_t *t)
{
    static bool started;
    if (!started) {
        started = true;
        lv_timer_set_period(t, 500);
    }
    ESP_LOGI("app", "自测：t=%u ms 内部余 %u B 最大块 %u B PSRAM 余 %u B",
             (unsigned)(esp_timer_get_time() / 1000),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    if (esp_timer_get_time() < 9000000) {
        return;
    }
    if (s_rapid_left-- <= 0) {
        lv_timer_delete(t);
        ESP_LOGI("app", "自测：连续切歌结束（内部余 %u B）",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        return;
    }
    int idx = music_player_current();
    int n = music_player_track_count();
    if (idx < 0 || n <= 0) {
        idx = 0;
    } else {
        idx = (idx + 1) % n;
    }
    ESP_LOGI("app", "自测：切到第 %d 首（还剩 %d 次）", idx, s_rapid_left);
    music_player_post_play(idx);
}
#endif

#ifndef SKIP_SELFTEST
#define SKIP_SELFTEST 0
#endif
#if SKIP_SELFTEST
static int s_skip_left;

static void selftest_skip_cb(lv_timer_t *t)
{
    static const int seq[] = {30, 38, 46, 50, 54, 0};
    static int step;
    if (s_skip_left <= 0) {
        lv_timer_delete(t);
        ESP_LOGI("app", "自测：连续切歌结束（内部余 %u B）",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        return;
    }    s_skip_left--;
    const int next = seq[step % (int)(sizeof(seq) / sizeof(seq[0]))];
    step++;
    ESP_LOGI("app", "自测：切到第 %d 首（还剩 %d 次）", next, s_skip_left);
    music_player_post_play(next);
}
#endif
#if SCAN_SELFTEST
static void selftest_scan_open_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    /* 回调本身就跑在 LVGL 任务里（lv_timer_handler 已持锁），再拿锁会超时 */
    ESP_LOGI("app", "自测：打开扫描音乐页");
    scan_ui_show();
}

static void selftest_scan_play_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI("app", "自测：播第 45 首（验证预渲染封面）");
    music_player_post_play(45);
}
static void selftest_scan_run_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI("app", "自测：开始扫描并导出封面");
    scan_ui_test_scan();
}
#endif
#if MENU_SELFTEST
/** 自测：页面打开 10 秒后触发一次搜索，验证 WiFi → HTTPS → JSON → 列表 */
static void selftest_online_play_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    online_ui_debug_play(0);
}


static void selftest_online_search_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI("app", "自测：在线音乐搜索 华语流行");
    online_ui_debug_search("赤伶");
}

/** 自测：直接打开"在线音乐"页，验证它构建不崩、WiFi 状态行正常 */
static void selftest_online_open_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI("app", "自测：打开在线音乐页");
    online_ui_show();
}
static void selftest_menu_open_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI("app", "自测：打开主菜单");
    menu_ui_show();
}
static void selftest_menu_open2_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI("app", "自测：再开一次主菜单（验证关掉后能重开）");
    menu_ui_show();
}
static void selftest_menu_close_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI("app", "自测：关闭主菜单");
    menu_ui_hide();
}
#endif

#if LYRICS_SELFTEST
static void selftest_open_lyrics_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI("app", "自测：直接打开歌词页");
    lyrics_ui_show(NULL);
    lyrics_ui_bench();
}
#endif

/**
 * 启动流程走到哪一步的标记。
 *
 * 放在 RTC 内存里（不进 C 初始化段），复位/panic 之后内容还在 —— 插卡反复
 * 重启时串口根本连不上，靠这个标记就能判断是卡在 SD 挂载、字体加载还是渲染。
 * 每次启动先打印"上次停在阶段 N"，然后清零。
 */
#define BOOT_STAGE_NONE       0u
#define BOOT_STAGE_DISPLAY    1u  /* display_init 完成 */
#define BOOT_STAGE_LVGL       2u  /* lvgl_port_init 完成 */
#define BOOT_STAGE_FIRST_FRAME 3u /* 首帧已刷完并点亮背光 */
#define BOOT_STAGE_SD_START   4u  /* 开始挂 SD 卡 */
#define BOOT_STAGE_SD_DONE    5u  /* SD 卡挂载完成 */
#define BOOT_STAGE_FONT_SCAN  6u  /* 开始 FreeType 加载字体 */
#define BOOT_STAGE_FONT_READY 7u  /* 字体创建成功 */
#define BOOT_STAGE_DEMO_SHOWN 8u  /* 字形演示页已显示 */
#define BOOT_STAGE_AUDIO      9u  /* 开始初始化 I2S / CS43131 */
#define BOOT_STAGE_AUDIO_READY 10u /* 音频输出就绪 */
#define BOOT_STAGE_TOUCH      11u /* 触摸控制器初始化 */
#define BOOT_STAGE_TOUCH_READY 12u /* 触摸已接入 LVGL */
#define BOOT_STAGE_KEYS       13u /* 按键任务启动 */
#define BOOT_STAGE_DONE       14u /* 全部完成 */

RTC_NOINIT_ATTR static uint32_t s_boot_stage;

static void boot_stage_mark(uint32_t stage)
{
    s_boot_stage = stage;
}

/**
 * 把 SD 卡状态拼成界面文字并回填到右上角。
 *
 * 在持 LVGL 锁的临界区里调用（本函数不做加锁，由调用方负责）。
 */
static void app_ui_update_sd_info(uint32_t read_kb_s)
{
    char text[96];

    if (!sd_card_is_mounted()) {
        snprintf(text, sizeof(text), "SD 未检测到");
        app_ui_set_sd_info(text);
        return;
    }

    uint64_t total_bytes = sd_card_get_total_bytes();
    uint32_t freq_khz = sd_card_get_real_freq_khz();

    if (read_kb_s > 0) {
        snprintf(text, sizeof(text), "SD 已挂载\n%.1f GB · %u MHz\n读 %.1f MB/s",
                 (double)total_bytes / (1024.0 * 1024.0 * 1024.0), (unsigned)(freq_khz / 1000),
                 (double)read_kb_s / 1024.0);
    } else {
        snprintf(text, sizeof(text), "SD 已挂载\n%.1f GB · %u MHz",
                 (double)total_bytes / (1024.0 * 1024.0 * 1024.0), (unsigned)(freq_khz / 1000));
    }
    app_ui_set_sd_info(text);
}

/**
 * 按键回调（在按键任务上下文执行，不是 LVGL 任务）。
 *
 * volume_control_step() 内部自己拿 LVGL 锁再改界面，所以这里不用加锁，
 * 但也**不能**在这里直接调用任何 LVGL API。
 */
static uint8_t load_brightness(void)
{
    uint8_t value = DISPLAY_DEFAULT_BRIGHTNESS;
    nvs_handle_t handle;
    if (nvs_open("ui", NVS_READONLY, &handle) == ESP_OK) {
        if (nvs_get_u8(handle, "brightness", &value) != ESP_OK || !value) {
            value = DISPLAY_DEFAULT_BRIGHTNESS;
        }
        nvs_close(handle);
    }
    return value;
}

static bool volume_ready;

esp_err_t app_settings_save_locked(void)
{
    esp_err_t result = volume_ready ? volume_control_save() : ESP_OK;
    if (boot_mode_get() == BOOT_PLAYER) {
        bool eq = local_eq_save();
        bool reader = reader_ui_save_progress();
        esp_err_t wifi = wifi_mgr_flush_verified();
        if (result == ESP_OK) result = wifi;
        if (result == ESP_OK && (!eq || !reader)) result = ESP_FAIL;
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open("ui", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, "brightness", display_get_brightness());
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    return result == ESP_OK ? err : result;
}

static void save_settings(void)
{
    if (!lvgl_port_lock(1000)) return;
    esp_err_t err = app_settings_save_locked();
    lvgl_port_unlock();
    if (err != ESP_OK) ESP_LOGW(TAG, "Settings save failed: %s", esp_err_to_name(err));
}

static void on_key_event(key_event_t ev)
{
    switch (ev) {
    case KEY_EVENT_SAVE_SETTINGS:
        if (boot_mode_get() == BOOT_UAC) volume_control_save();
        else save_settings();
        break;
    case KEY_EVENT_VOL_UP:
        /* 音量设置页在前台时按键归它（调选中的那一行），否则才是全局音量 */
        if (settings_volume_ui_handle_key(+VOLUME_STEP_SHORT)) {
            break;
        }
        volume_control_step(+VOLUME_STEP_SHORT);
        break;
    case KEY_EVENT_VOL_DOWN:
        if (settings_volume_ui_handle_key(-VOLUME_STEP_SHORT)) {
            break;
        }
        volume_control_step(-VOLUME_STEP_SHORT);
        break;
    case KEY_EVENT_VOL_DOWN_FAST:
        if (settings_volume_ui_handle_key(-VOLUME_STEP_REPEAT)) {
            break;
        }
        volume_control_step(-VOLUME_STEP_REPEAT);   /* 长按加速，快速调小 */
        break;
    default:
        break;
    }
}

/* 把关键任务实际绑在哪个核打出来：改绑核之后一眼能看出有没有生效 */
static void log_task_cores(void)
{
    static const char *names[] = {
        "LVGL", "touch_irq", "keys", "music_cmd",          /* 应当都在 CPU0 */
        "cover", "espaudio_dec", "online", "wifi",         /* 应当都在 CPU1 */
    };

    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        TaskHandle_t h = xTaskGetHandle(names[i]);
        if (h != NULL) {
            ESP_LOGI(TAG, "  %-12s -> CPU%d", names[i], (int)xTaskGetCoreID(h));
        }
    }
}

void app_main(void)
{
    /* 先把上一次启动停在哪一步报出来：插卡反复重启时这是唯一能拿到线索的地方 */
    uint32_t last_stage = s_boot_stage;
    if (last_stage > BOOT_STAGE_DONE) {
        last_stage = BOOT_STAGE_NONE; /* 首次上电时 RTC 内存是随机值 */
    }
    ESP_LOGI(TAG, "================ ESP32-S31 LVGL 8.4.0 基础显示 ================");
    ESP_LOGI(TAG, "复位原因 %d（1=上电 3=软件 4=panic 5=INT_WDT 6=TASK_WDT 8=掉电 12=USB）"
                  "，上次停在阶段 %u（0=正常 1=屏 2=LVGL 3=首帧 4/5=SD卡 6/7=字体 8=演示页 9=完成）",
             (int)esp_reset_reason(), (unsigned)last_stage);
    boot_stage_mark(BOOT_STAGE_NONE);

    /* 0. NVS：音量等少量设置存在这里。
     *    版本升级后 NVS 结构不兼容会返回 NO_FREE_PAGES / NEW_VERSION_FOUND，
     *    这时擦掉重来 —— 丢的只是音量和皮肤，比开机卡死好。 */
    {
        esp_err_t nvs_err = nvs_flash_init();
        if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
            ESP_LOGW(TAG, "NVS 需要重建（%s），擦除后重试", esp_err_to_name(nvs_err));
            ESP_ERROR_CHECK(nvs_flash_erase());
            nvs_err = nvs_flash_init();
        }
        if (nvs_err != ESP_OK) {
            ESP_LOGW(TAG, "NVS 初始化失败（%s），音量等设置将不保存", esp_err_to_name(nvs_err));
        }
    }

    /* 1. 屏：初始化完成后背光亮度是 0（初始化命令表里 0x51=0），先别亮 */
    /* 传输完成回调由 esp_lvgl_adapter 注册到 panel_io，display 层不再挂 flush 回调 */
    usb_disk_load();
    boot_mode_t mode = boot_mode_get();
    ESP_LOGI(TAG, "boot mode: %s", mode == BOOT_UAC ? "UAC" : mode == BOOT_DISK ? "USB" : "player");
    if (mode == BOOT_PLAYER) wireless_mode_load();
    ESP_ERROR_CHECK(display_init(NULL, NULL));
    boot_stage_mark(BOOT_STAGE_DISPLAY);

    /* 2. LVGL 移植层：依赖面板句柄，必须排在 display 之后 */
    ESP_ERROR_CHECK(lvgl_port_init(display_get_panel_handle()));
    boot_stage_mark(BOOT_STAGE_LVGL);

    /* 3. 画首帧 → 同步刷满整屏 → 再点亮 */
    if (lvgl_port_lock(0)) {
        if (mode != BOOT_PLAYER) menu_ui_usb_screen();
        else app_ui_create();
        lv_refr_now(NULL); /* 强制立刻刷新一次，确保点亮前整屏已经有内容 */
        ESP_ERROR_CHECK(display_set_brightness(load_brightness()));
        lvgl_port_unlock();
        boot_stage_mark(BOOT_STAGE_FIRST_FRAME);
        ESP_LOGI(TAG, "首帧已点亮（亮度 %d）", display_get_brightness());
    } else {
        ESP_LOGE(TAG, "没拿到 LVGL 锁，首帧未绘制");
    }

    /* 4. 触摸控制器：CST820 复位要等约 400ms，所以放在首帧点亮之后，
     *    这样开机画面已经可见，不会白屏半秒。失败只 WARN（界面仍能显示）。 */
    boot_stage_mark(BOOT_STAGE_TOUCH);
    if (touch_init() == ESP_OK) {
        lvgl_port_set_touch_handle(touch_get_handle());
        boot_stage_mark(BOOT_STAGE_TOUCH_READY);
    } else {
        ESP_LOGW(TAG, "触摸初始化失败，界面只能看不能点");
    }

    if (usb_disk_selected()) {
        esp_err_t err = usb_disk_start();
        ESP_LOGI(TAG, "USB MSC: %s", esp_err_to_name(err));
        if (err != ESP_OK && lvgl_port_lock(0)) {
            menu_ui_usb_error();
            lvgl_port_unlock();
        }
        boot_stage_mark(BOOT_STAGE_DONE);
        return;
    }

    if (mode == BOOT_PLAYER) board_clock_init(touch_get_i2c_bus());

    /* 9. 音频输出：先立 I2S1（32bit slot），再给 CS43131 上电配置。
     *    顺序不能反：DAC 的上电时序要求 ASP 时钟已经存在。
     *    两者都失败也只 WARN，界面照常工作。 */
    boot_stage_mark(BOOT_STAGE_AUDIO);
    i2s_chan_handle_t tx = NULL;
    if (audio_out_init(&tx) == ESP_OK) {
        audio_out_dac_init();
        /* DAC 就绪之后才能写音量寄存器，所以音量初始化必须排在它后面 */
        volume_ready = volume_control_init() == ESP_OK;
        boot_stage_mark(BOOT_STAGE_AUDIO_READY);
    } else {
        ESP_LOGW(TAG, "I2S 初始化失败，跳过音频播放");
    }

    if (mode == BOOT_UAC) {
        esp_err_t err = usb_audio_start();
        ESP_LOGI(TAG, "USB Audio: %s", esp_err_to_name(err));
        if (err != ESP_OK && lvgl_port_lock(0)) {
            menu_ui_usb_error();
            lvgl_port_unlock();
        }
        if (touch_get_i2c_bus()) keys_init(touch_get_i2c_bus(), on_key_event);
        boot_stage_mark(BOOT_STAGE_DONE);
        return;
    }
    /* 5. SD 卡：挂载失败不影响开机，界面显示"未检测到"即可 */
    boot_stage_mark(BOOT_STAGE_SD_START);
    esp_err_t sd_ret = sd_card_init();
    uint32_t sd_read_kb_s = 0;
    if (sd_ret == ESP_OK) {
        boot_stage_mark(BOOT_STAGE_SD_DONE);
        online_login_restore();
        uint64_t total = sd_card_get_total_bytes();
        uint64_t free_bytes = sd_card_get_free_bytes();
        ESP_LOGI(TAG, "SD 容量 %.1f GB，可用 %.1f GB，卡 ID %016llx",
                 (double)total / (1024.0 * 1024.0 * 1024.0),
                 (double)free_bytes / (1024.0 * 1024.0 * 1024.0),
                 (unsigned long long)sd_card_get_id());

#if CONFIG_SD_CARD_BENCHMARK
        /* 读吞吐量自测：用来判断当前时钟对走线还有多少余量 */
        sd_read_kb_s = sd_card_benchmark_read_kb_s();
#endif
    } else {
        ESP_LOGW(TAG, "SD 卡不可用（%s），继续启动", esp_err_to_name(sd_ret));
    }

    /* 6. 回填 SD 状态到界面（非 LVGL 任务改 UI 必须持锁） */
    if (lvgl_port_lock(1000)) {
        app_ui_update_sd_info(sd_read_kb_s);
        lvgl_port_unlock();
    }

    /* 7. FreeType + SD 卡字体：从 /sdcard/fonts 里挑一个 .ttf 按 24px 光栅化，
     *    成功后打印行高与字形自检（'A' / '永'），失败只 WARN。
     *    字体本身留给后面的界面用（播放器界面的中文标题），不影响显示链路 */
    if (sd_card_is_mounted()) {
        boot_stage_mark(BOOT_STAGE_FONT_SCAN);
        if (lvgl_port_lock(5000)) {
            ESP_LOGI(TAG, "加载字体前：内部 RAM 余量 %u B，PSRAM 余量 %u B",
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
            esp_err_t font_ret = font_ttf_init();
            if (font_ret == ESP_OK) {
                boot_stage_mark(BOOT_STAGE_FONT_READY);
                ESP_LOGI(TAG, "字体加载后：内部 RAM 余量 %u B，PSRAM 余量 %u B",
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
            } else {
                ESP_LOGW(TAG, "TTF 字体未加载（%s），界面用内置拉丁字库", esp_err_to_name(font_ret));
            }
            lvgl_port_unlock();
        }
    } else {
        ESP_LOGW(TAG, "SD 卡未挂载，跳过 FreeType 字体加载");
    }

    if (tx != NULL) {
        /* 封面画布要先于音乐模块就绪：起播时元数据回调会立刻把封面交过来 */
        cover_art_init();
        lyrics_style_init(); /* 歌词背景样式（NVS 里的 ui/lbg_v2），默认纯黑 */
    }
    if (lvgl_port_lock(5000)) {
        player_ui_show();
        if (tx != NULL) {
            music_player_init();
            menu_ui_open_startup_page();
        }
        boot_stage_mark(BOOT_STAGE_DEMO_SHOWN);
        lvgl_port_unlock();
    }

    /* 11. 按键：下键 GPIO61 + 上键（AXP2101 电源键，挂在 I²C0 上）。
     *     放最后：按键任务一起来就可能立刻调音量，此时 DAC / 音量状态 / 界面都已就绪。 */
    boot_stage_mark(BOOT_STAGE_KEYS);
    if (keys_init(touch_get_i2c_bus(), on_key_event) != ESP_OK) {
        ESP_LOGW(TAG, "按键初始化失败，音量只能靠代码调");
    }

    ESP_LOGI(TAG, "内部 RAM 余量 %u B，最大连续块 %u B",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    log_task_cores();
    ESP_LOGI(TAG, "初始化完成，界面已交给 LVGL 任务刷新");
    boot_stage_mark(BOOT_STAGE_DONE);
    bt_music_restore();

#if LYRICS_SELFTEST
    /* 临时的自测钩子：没有手指按屏幕时也能进歌词页，方便看日志/截图排问题。
       用 lv_timer 一个周期后建，回调跑在 LVGL 任务里（天然持锁）。 */
    lv_timer_create(selftest_open_lyrics_cb, 8000, NULL);
#endif
#if RAPID_SELFTEST
    lv_timer_create(selftest_rapid_cb, 2000, NULL);
#endif
#if LIST_SELFTEST
    lv_timer_create(selftest_open_list2_cb, 6000, NULL);
#endif
#if VOL_SELFTEST
    lv_timer_create(selftest_vol_cb, 8000, NULL);
#endif
#if MENU_SELFTEST
    lv_timer_create(selftest_menu_open_cb, 6000, NULL);
    lv_timer_create(selftest_menu_close_cb, 10000, NULL);
    lv_timer_create(selftest_menu_open2_cb, 13000, NULL);
    lv_timer_create(selftest_online_open_cb, 15000, NULL);
    lv_timer_create(selftest_online_search_cb, 38000, NULL);
        lv_timer_create(selftest_online_play_cb, 62000, NULL);
#endif
#if SCAN_SELFTEST
    lv_timer_create(selftest_scan_open_cb, 8000, NULL);
    lv_timer_create(selftest_scan_run_cb, 12000, NULL);
    lv_timer_create(selftest_scan_play_cb, 45000, NULL);
#endif
#if SKIP_SELFTEST
    /* 临时自测：12 秒后切到第 30 首（有封面），只切一次，观察封面刷新后的重绘区域 */
    s_skip_left = 1;
    lv_timer_create(selftest_skip_cb, 12000, NULL);
#endif
#if PLAY_SELFTEST
    lv_timer_create(selftest_play_cb, 15000, NULL);
#endif
#if ORDER_SELFTEST
    lv_timer_create(selftest_order_start_cb, 6000, NULL);
#endif
#if ONLINE_SELFTEST
    lv_timer_create(st_online_open_cb, 6000, NULL);
    lv_timer_create(st_online_play_cb, 6150, NULL);
    lv_timer_create(st_online_search_cb, 15000, NULL);
    lv_timer_create(st_online_close_cb, 71000, NULL);
    lv_timer_create(st_online_reopen_cb, 73000, NULL);
    lv_timer_create(st_online_close2_cb, 75000, NULL);
#endif
#if NAV_SELFTEST
    lv_timer_create(st_nav_grid_cb, 8000, NULL);
    lv_timer_create(st_nav_play_settings_cb, 10000, NULL);
    lv_timer_create(st_nav_play_settings_exit_cb, 12000, NULL);
    lv_timer_create(st_nav_grid_exit_cb, 14000, NULL);
    lv_timer_create(st_nav_list_cb, 19000, NULL);
    lv_timer_create(st_nav_scan_cb, 21000, NULL);
    lv_timer_create(st_nav_scan_exit_cb, 23000, NULL);
    lv_timer_create(st_nav_list_exit_cb, 25000, NULL);
#endif
}
