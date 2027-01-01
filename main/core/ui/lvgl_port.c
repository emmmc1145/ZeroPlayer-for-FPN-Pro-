/**
 * @file lvgl_port.c
 * @brief LVGL 8.4 移植层实现（基于 espressif/esp_lvgl_adapter）
 *
 * 刷屏链路（由适配器接管）：
 *   LVGL 部分刷新 → 适配器 v8 bridge flush → 本工程补丁：RGB565 字节交换 + cache 回写
 *   → esp_lcd_panel_draw_bitmap → QSPI 异步搬运 → panel_io 传输完成中断 → lv_disp_flush_ready
 *
 * 适配器职责：
 *   - lv_init()、tick（esp_timer 周期调 lv_tick_inc，所以 sdkconfig 不能再开 LV_TICK_CUSTOM）
 *   - LVGL 任务（名字 "lvgl"，栈/优先级/核数由 adapter cfg 指定）
 *   - 显示注册、绘制缓冲分配
 *   - 递归互斥锁（esp_lv_adapter_lock/unlock）
 *
 * 本文件职责：
 *   - 把本工程的面板/尺寸交给适配器
 *   - 触摸输入设备 + INT 立即唤醒任务
 *   - 滑动方向判定（与触摸读取同步，早于 LVGL 事件派发）
 */
#include "core/ui/lvgl_port.h"

#include "ui/quick_panel.h"
#include "core/hardware/usb_disk.h"
#include <string.h>

#include "core/hardware/display.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_lv_adapter.h"
#include "esp_lv_adapter_display.h"

static const char *TAG = "lvgl_port";

/* LVGL 任务固定 Core0：UI 与刷屏在同一个核，避免跨核抢占导致掉帧 */
#define LVGL_TASK_CORE  0
#define LVGL_TASK_PRIO  2
/* FreeType 中文字形在刷新路径里现场光栅化（光栅化器渲染池已压到 4KB，
 * 见 main/core/ui/ftoption_lvgl.h），加上解码/线性变换那一串，12KB 会爆栈。 */
#define LVGL_TASK_STACK (20 * 1024)

static lv_disp_t *s_disp;
static lv_timer_t *s_swipe_timer;

static lv_indev_t *s_indev;
static lv_indev_drv_t s_indev_drv;

/* 触摸句柄：触摸控制器初始化完成（约 400ms 复位）后才由
 * lvgl_port_set_touch_handle() 填进来，在此之前 read_cb 一律报"松开" */
static esp_lcd_touch_handle_t s_touch;
/* 触摸中断唤醒的任务：INT 下降沿一到就立刻读一次坐标并派发事件 */
static TaskHandle_t s_touch_task;
/* 记住最后一次有效坐标：手抬起后 LVGL 仍会用这个点判断"松开在哪" */
static uint16_t s_last_x;
static uint16_t s_last_y;

/* ---------------- 脏区对齐 ---------------- */

/**
 * 把脏区起点/终点对齐到偶数像素：
 * 460x460 RGB565 下起点落在奇数像素会让每行像素流从 32bit 边界中间开始，
 * QSPI 的 4 线打包效率下降（严重时出现错位色带）。
 */
static void rounder_cb(lv_area_t *area, void *user_data)
{
    (void)user_data;
    area->x1 &= ~1;
    area->y1 &= ~1;
    area->x2 |= 1;
    area->y2 |= 1;
}

/* ---------------- 共享手势判定 ---------------- */
/* 手势在 touch_read_cb 里判定：坐标读取和判定同一条路径，s_touch_moved 一定
   先于 CLICKED 置位，快速一划也不会把下面的行"点"了。 */
#define GEST_MOVE_PX      12    /* 超过这个位移就算"移动过"，后续 CLICKED 作废 */
#define GEST_SWIPE_X      45    /* 横向滑动的判定距离（放小一点，手指横滑本来就不长） */
#define GEST_SWIPE_Y      24    /* 纵向滑动的判定距离（翻页门槛低一点） */

static lvgl_port_swipe_cb_t s_swipe_cb;
static bool s_slider_drag;
static bool s_touch_down;
static bool s_touch_moved;
static lv_point_t s_touch_pt;
/* 拖动过程中四个方向各自走到的最大位移：抬起时按"最远的那个方向"判，
   不能只看最后一刻的坐标——滑到屏幕边缘手指回弹一下就会把上滑记成下滑
   （列表页下滑是返回，于是"上滑误触返回"）。 */
static int32_t s_max_left;
static int32_t s_max_right;
static int32_t s_max_up;
static int32_t s_max_down;
/* 上一次按下的采样时刻：切歌时 LVGL 锁被长时间占住，抬起会漏掉，
   于是 s_touch_down 一直挂着 true，下一次按下就永远记不到新起点 */
static int64_t s_press_us;
/* 待执行的手势方向（0 = 没有）：由 touch_read_cb 记下，LVGL 定时器任务里在
   lv_timer_handler() 之后统一执行，避免在输入读回调里切屏。 */
static volatile lv_dir_t s_pending_swipe;

/** 执行挂起的手势动作：15ms 定时器每拍调一次（在 LVGL 任务持锁期间） */
static void lvgl_port_dispatch_swipe(void)
{
    const lv_dir_t dir = s_pending_swipe;
    if (dir == 0) {
        return;
    }
    s_pending_swipe = 0;
    /* 补一个短暂的"已移动"标记窗口：切换屏幕后落在新屏幕上的那次点击
       也不该被当成点击（部分页面没加 touch_moved 判断）。 */
    s_touch_moved = true;
    ESP_LOGI(TAG, "手势：%s", (dir == LV_DIR_LEFT) ? "左滑" :
                              (dir == LV_DIR_RIGHT) ? "右滑" :
                              (dir == LV_DIR_TOP) ? "上滑" : "下滑");
    if ((boot_mode_get() != BOOT_PLAYER || !quick_panel_swipe(dir)) && s_swipe_cb != NULL) {
        s_swipe_cb(dir);
    }
}

static void swipe_dispatch_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    lvgl_port_dispatch_swipe();
}

lvgl_port_swipe_cb_t lvgl_port_get_swipe_cb(void)
{
    return s_swipe_cb;
}

void lvgl_port_set_swipe_cb(lvgl_port_swipe_cb_t cb)
{
    s_swipe_cb = cb;
}

/* 切屏时清掉这次触摸的记账 */
void lvgl_port_reset_gesture(void)
{
    s_touch_down = false;
    s_touch_moved = false;
    s_max_left = 0;
    s_max_right = 0;
    s_max_up = 0;
    s_max_down = 0;
    s_pending_swipe = 0;
}

bool lvgl_port_touch_moved(void)
{
    return s_touch_moved;
}

/**
 * LVGL 输入设备读取回调（由 LVGL 的读定时器每 ~10ms 调一次）
 *
 * esp_lcd_touch 的模型是"先 read_data 把寄存器搬进句柄，再 get_data 取坐标"，
 * 所以这里两步都要调。CST820 是单点触摸，只取 coords[0]。
 */
static void touch_read_cb(lv_indev_drv_t *indev_drv, lv_indev_data_t *data)
{
    (void)indev_drv;

    data->state = LV_INDEV_STATE_RELEASED;

    if (s_touch != NULL) {
        esp_lcd_touch_read_data(s_touch);

        esp_lcd_touch_point_data_t pts[CONFIG_ESP_LCD_TOUCH_MAX_POINTS];
        uint8_t cnt = 0;
        if (esp_lcd_touch_get_data(s_touch, pts, &cnt, CONFIG_ESP_LCD_TOUCH_MAX_POINTS) == ESP_OK &&
            cnt > 0) {
            s_last_x = pts[0].x;
            s_last_y = pts[0].y;
            data->state = LV_INDEV_STATE_PRESSED;
        }
    }

    /* ---- 手势判定放在这里：和坐标读取同步，先于 LVGL 派发事件 ---- */
    if (data->state == LV_INDEV_STATE_PRESSED) {
        const int64_t now_us = esp_timer_get_time();
        if (s_touch_down && (now_us - s_press_us) > 400000) {
            s_touch_down = false;   /* 400ms 没有新的按下采样：上一次的抬起被漏掉了 */
        }
        s_press_us = now_us;
        if (!s_touch_down) {
            s_touch_down = true;
            s_touch_pt.x = s_last_x;
            s_touch_pt.y = s_last_y;
            lv_point_t point = s_touch_pt;
            lv_obj_t *target = lv_indev_search_obj(lv_layer_top(), &point);
            if (!target && lv_scr_act()) {
                point = s_touch_pt;
                target = lv_indev_search_obj(lv_scr_act(), &point);
            }
            s_slider_drag = target && (lv_obj_has_class(target, &lv_slider_class) ||
                                       lv_obj_has_flag(target, LV_OBJ_FLAG_USER_1));
            s_touch_moved = false;
            s_max_left = 0;
            s_max_right = 0;
            s_max_up = 0;
            s_max_down = 0;
            /* 惯性滑行中按下去是"刹车"：LVGL 会在这次按下时掐掉滑行
               （lv_indev.c:847-850），松手时这一下仍可能变成 CLICKED 落到行上
               误触发切歌，所以刹车这一按直接记成"移动过"。 */
            if (s_indev != NULL && lv_indev_get_scroll_obj(s_indev) != NULL) {
                s_touch_moved = true;
            }
        } else {
            const int32_t dlx = s_last_x - s_touch_pt.x;
            const int32_t dly = s_last_y - s_touch_pt.y;
            if (dlx > GEST_MOVE_PX || dlx < -GEST_MOVE_PX ||
                dly > GEST_MOVE_PX || dly < -GEST_MOVE_PX) {
                s_touch_moved = true;
            }
            /* 四个方向各自记最远到过哪里：中间几次采样丢了也不怕，最后回弹也不影响 */
            if (dlx > s_max_right) { s_max_right = dlx; }
            if (dlx < -s_max_left) { s_max_left = -dlx; }
            if (dly > s_max_down) { s_max_down = dly; }
            if (dly < -s_max_up) { s_max_up = -dly; }
        }
    } else if (s_touch_down) {
        s_touch_down = false;
        const int32_t dx = (s_max_right >= s_max_left) ? s_max_right : -s_max_left;
        const int32_t dy = (s_max_down >= s_max_up) ? s_max_down : -s_max_up;
        const int32_t adx = (dx < 0) ? -dx : dx;
        const int32_t ady = (dy < 0) ? -dy : dy;

        if (!s_slider_drag) {
            const bool h_ok = (adx >= GEST_SWIPE_X) && (adx > ady * 2 || ady < GEST_SWIPE_Y);
            const bool v_ok = (ady >= GEST_SWIPE_Y) && (ady > adx / 2);
            if (h_ok) {
                s_touch_moved = true;
                s_pending_swipe = (dx > 0) ? LV_DIR_RIGHT : LV_DIR_LEFT;
            } else if (v_ok) {
                s_touch_moved = true;
                s_pending_swipe = (dy > 0) ? LV_DIR_BOTTOM : LV_DIR_TOP;
            }
        }
    }

    data->point.x = s_last_x;
    data->point.y = s_last_y;
}

/**
 * 触摸 INT 中断服务函数（GPIO45 下降沿，由 esp_lcd_touch 的引脚配置决定）
 *
 * 这里只发一个任务通知：CST820 的 INT 在读走数据后才会释放，所以"读"必须
 * 放在任务里做，ISR 里做 I²C 事务会把中断拖到几百微秒。
 */
static void IRAM_ATTR touch_int_isr(esp_lcd_touch_handle_t tp)
{
    (void)tp;
    BaseType_t hp = pdFALSE;
    if (s_touch_task != NULL) {
        vTaskNotifyGiveFromISR(s_touch_task, &hp);
        /* 被唤醒的是更高优先级任务时立刻让出 CPU，把延迟压到最低 */
        portYIELD_FROM_ISR(hp);
    }
}

/**
 * 触摸中断任务：被通知后立刻读一次坐标并派发 LVGL 事件。
 *
 * 为什么不是纯中断驱动：CST820 的 INT 边沿全部可靠，但万一漏掉一个边沿
 * （比如正好在等锁），输入状态就会一直卡在"按下"。所以保留 10ms 的轮询作兜底，
 * 中断只负责"让这一次触摸提前几十毫秒生效"。
 */
static void touch_irq_task(void *arg)
{
    (void)arg;
    while (1) {
        /* 等 INT；超时 1 秒只是为了让任务有个周期性心跳，不承担轮询职责 */
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000)) == 0) {
            continue;
        }
        if (lvgl_port_lock(100)) {
            if (s_indev != NULL && s_indev_drv.read_timer != NULL) {
                lv_indev_read_timer_cb(s_indev_drv.read_timer);   /* 立刻读 + 立刻派发按下/松开事件 */
            }
            lvgl_port_unlock();
        }
    }
}

void lvgl_port_set_touch_handle(esp_lcd_touch_handle_t tp)
{
    s_touch = tp;

    if (tp != NULL) {
        /* 建一个"触摸中断专用"任务：INT 下降沿到了就马上读一次，不用等轮询周期。
         * 栈给 12KB：这里会直接派发 LVGL 事件，按钮回调在这个任务里执行。 */
        if (xTaskCreatePinnedToCore(touch_irq_task, "touch_irq", 12 * 1024, NULL, 5, &s_touch_task,
                                    LVGL_TASK_CORE) != pdPASS) {
            ESP_LOGW(TAG, "触摸中断任务创建失败，退回纯轮询");
            s_touch_task = NULL;
        } else {
            esp_err_t ret = esp_lcd_touch_register_interrupt_callback(tp, touch_int_isr);
            if (ret != ESP_OK) {
                ESP_LOGW(TAG, "注册触摸中断失败（%s），退回纯轮询", esp_err_to_name(ret));
            }
        }
    }

    ESP_LOGI(TAG, "触摸输入已接入 LVGL（%s）", tp ? "CST820 + INT 立即唤醒" : "无控制器");
}

/* ---------------- 对外接口 ---------------- */

esp_err_t lvgl_port_init(esp_lcd_panel_handle_t panel_handle)
{
    ESP_RETURN_ON_FALSE(panel_handle != NULL, ESP_ERR_INVALID_ARG, TAG, "面板句柄为空");
    ESP_RETURN_ON_FALSE(s_disp == NULL, ESP_ERR_INVALID_STATE, TAG, "LVGL 已经初始化过");

    esp_lv_adapter_config_t adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_cfg.task_stack_size = LVGL_TASK_STACK;
    adapter_cfg.task_priority = LVGL_TASK_PRIO;
    adapter_cfg.task_core_id = LVGL_TASK_CORE;
    adapter_cfg.task_min_delay_ms = 5;
    adapter_cfg.task_max_delay_ms = 20;
    ESP_RETURN_ON_ERROR(esp_lv_adapter_init(&adapter_cfg), TAG, "初始化 esp_lvgl_adapter 失败");

    esp_lv_adapter_display_config_t disp_cfg = ESP_LV_ADAPTER_DISPLAY_SPI_WITH_PSRAM_TE_DEFAULT_CONFIG(
        panel_handle, display_get_panel_io_handle(), DISPLAY_H_RES, DISPLAY_V_RES,
        ESP_LV_ADAPTER_ROTATE_0, DISPLAY_PIN_TE, DISPLAY_QSPI_PCLK_HZ,
        4, DISPLAY_BIT_PER_PX);
    disp_cfg.profile.use_psram = true;
    disp_cfg.profile.buffer_height = DISPLAY_V_RES;
    disp_cfg.profile.require_double_buffer = false; /* TE_SYNC 按适配器要求只分配单缓冲 */
    lv_display_t *disp = esp_lv_adapter_register_display(&disp_cfg);
    ESP_RETURN_ON_FALSE(disp != NULL, ESP_ERR_NO_MEM, TAG, "注册 LVGL 显示失败");
    s_disp = disp;

    ESP_RETURN_ON_ERROR(esp_lv_adapter_set_area_rounder_cb(disp, rounder_cb, NULL), TAG,
                        "注册脏区对齐回调失败");

    /* 触摸输入设备：句柄可以先空着，触摸初始化完成后 lvgl_port_set_touch_handle() 填 */
    lv_indev_drv_init(&s_indev_drv);
    s_indev_drv.type = LV_INDEV_TYPE_POINTER;
    s_indev_drv.scroll_throw = 8;
    s_indev_drv.read_cb = touch_read_cb;
    s_indev = lv_indev_drv_register(&s_indev_drv);
    ESP_RETURN_ON_FALSE(s_indev != NULL, ESP_ERR_NO_MEM, TAG, "注册 LVGL 输入设备失败");
    /* 读周期默认由 LV_DISP_DEF_REFR_PERIOD 决定；降到 10ms 作 INT 兜底 */
    if (s_indev_drv.read_timer != NULL) {
        lv_timer_set_period(s_indev_drv.read_timer, 10);
    }

    /* 手势派发定时器：LVGL 任务持锁运行，每 15ms 检查一次挂起手势 */
    s_swipe_timer = lv_timer_create(swipe_dispatch_timer_cb, 15, NULL);
    ESP_RETURN_ON_FALSE(s_swipe_timer != NULL, ESP_ERR_NO_MEM, TAG, "创建手势定时器失败");

    ESP_RETURN_ON_ERROR(esp_lv_adapter_start(), TAG, "启动 LVGL 任务失败");

    ESP_LOGI(TAG, "LVGL RGB565 %dx%d, %s, rows=%u, buffers=%d, TE=GPIO%d, QSPI=%dMHz",
             DISPLAY_H_RES, DISPLAY_V_RES, disp_cfg.profile.use_psram ? "PSRAM" : "internal",
             (unsigned)disp_cfg.profile.buffer_height, disp_cfg.profile.require_double_buffer ? 2 : 1,
             DISPLAY_PIN_TE, DISPLAY_QSPI_PCLK_HZ / 1000000);
    return ESP_OK;
}

bool lvgl_port_lock(uint32_t timeout_ms)
{
    if (!esp_lv_adapter_is_initialized()) {
        return false;
    }
    const int32_t wait = (timeout_ms == 0) ? -1 : (int32_t)timeout_ms;
    return esp_lv_adapter_lock(wait) == ESP_OK;
}

void lvgl_port_unlock(void)
{
    if (esp_lv_adapter_is_initialized()) {
        esp_lv_adapter_unlock();
    }
}
