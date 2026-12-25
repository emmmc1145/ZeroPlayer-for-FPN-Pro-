/**
 * @file lyrics_bg.c
 * @brief 歌词页背景：封面 → 高斯模糊位图（异步，CPU1 上跑，出图后一次性换上）
 *
 * 为什么不直接在 460x460 上做：可分离卷积是 O(W·H·R)，460 宽时一帧要几千万次运算；
 * 降 4 倍后同样"视觉半径"只要 1/16 的像素和 1/4 的半径，总代价约 1/64。
 *
 * 双缓冲：界面可能正显示上一张模糊图，此时新一张要写另一块缓冲，
 * **不能原地覆盖**——否则 LVGL 正在读的像素会被改到一半，屏幕上就是一条条横向怪线。
 *
 * 缓存一致性：像素在 CPU1 上写、LVGL 在 CPU0 上读。写完先 C2M（把 CPU1 的脏行写回
 * PSRAM），再 IPC 到 CPU0 做 M2C（作废读方的旧行）。只做 M2C 会读到写了一半的内容。
 */
#include "ui/lyrics_bg.h"

#include <stdbool.h>
#include <string.h>

#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_ipc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include "core/music/cover_art.h"

#define TAG "lyrics_bg"

#define BG_SIZE      460                 /* 屏幕（也是封面画布）边长 */
#define BG_SMALL      92                 /* 缩小倍数 5：92 ≈ 460/5，比 1/4 更平滑 */
#define BG_RADIUS     3                  /* 低分辨率上的盒式半径（视觉上约 15px 模糊） */
#define BG_PASSES     4                  /* 4 遍盒式比 3 遍更接近高斯，过渡更软 */
#define BG_SCALE (BG_SIZE / BG_SMALL)
#define BG_UNIT 1024u
#define BG_TASK_PRIO  2
#define BG_TASK_STACK 4096

static uint16_t *s_buf[2];               /* 两块 460x460 RGB565（PSRAM，常驻） */
static lv_image_dsc_t s_dsc[2];          /* 各自常驻的描述符：换图靠切换描述符指针完成 */
static volatile int s_ready_idx = -1;    /* 已经烘焙好的那一块；-1 表示还没有 */
static uint16_t *s_plane;
static uint16_t *s_row;
static volatile uint32_t s_req_gen;      /* 已请求的封面代数 */
static volatile uint32_t s_done_gen;     /* 已烘焙完成的封面代数 */
static TaskHandle_t s_task;

static inline uint16_t *plane(int c)
{
    return s_plane + (size_t)c * BG_SMALL * BG_SMALL;
}

static inline size_t bg_bytes(void)
{
    return ((size_t)BG_SIZE * BG_SIZE * 2 + 63u) & ~(size_t)63u;
}

/** 在 CPU0 上执行：把本核 L1 里的旧行作废，否则 LVGL 会读到上一张封面的像素 */
static void invalidate_on_ui_core(void *arg)
{
    esp_cache_msync(arg, bg_bytes(), ESP_CACHE_MSYNC_FLAG_DIR_M2C);
}

static void kick_task(void)
{
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

static void downscale_planes(const uint16_t *src, int w, int h, int stride_px)
{
    for (int y = 0; y < BG_SMALL; y++) {
        const int sy0 = (y * h) / BG_SMALL;
        const int sy1 = ((y + 1) * h + BG_SMALL - 1) / BG_SMALL;
        uint16_t *pr = plane(0) + (size_t)y * BG_SMALL;
        uint16_t *pg = plane(1) + (size_t)y * BG_SMALL;
        uint16_t *pb = plane(2) + (size_t)y * BG_SMALL;
        for (int x = 0; x < BG_SMALL; x++) {
            const int sx0 = (x * w) / BG_SMALL;
            const int sx1 = ((x + 1) * w + BG_SMALL - 1) / BG_SMALL;
            uint32_t ar = 0, ag = 0, ab = 0, n = 0;
            for (int yy = sy0; yy < sy1; yy++) {
                const uint16_t *row = src + (size_t)yy * stride_px;
                for (int xx = sx0; xx < sx1; xx++) {
                    const uint16_t v = row[xx];
                    ar += (v >> 11) & 0x1F;
                    ag += (v >> 5) & 0x3F;
                    ab += v & 0x1F;
                    n++;
                }
            }
            if (n == 0) {
                n = 1;
            }
            pr[x] = (ar * BG_UNIT + n / 2) / n;
            pg[x] = (ag * BG_UNIT + n / 2) / n;
            pb[x] = (ab * BG_UNIT + n / 2) / n;
        }
    }
}

/** 单平面横向盒式（边缘夹取），结果写回同一平面 */
static void box_h(uint16_t *p)
{
    const int win = BG_RADIUS * 2 + 1;
    for (int y = 0; y < BG_SMALL; y++) {
        uint16_t *row = p + (size_t)y * BG_SMALL;
        uint32_t sum = 0;
        for (int d = -BG_RADIUS; d <= BG_RADIUS; d++) {
            int xx = d < 0 ? 0 : (d >= BG_SMALL ? BG_SMALL - 1 : d);
            sum += row[xx];
        }
        for (int x = 0; x < BG_SMALL; x++) {
            s_row[x] = (sum + win / 2) / win;
            const int xa = x - BG_RADIUS;
            const int xb = x + BG_RADIUS + 1;
            sum -= row[xa < 0 ? 0 : xa];
            sum += row[xb >= BG_SMALL ? BG_SMALL - 1 : xb];
        }
        memcpy(row, s_row, BG_SMALL * sizeof(*s_row));
    }
}

/** 单平面纵向盒式（边缘夹取），结果写回同一平面 */
static void box_v(uint16_t *p)
{
    const int win = BG_RADIUS * 2 + 1;
    for (int x = 0; x < BG_SMALL; x++) {
        uint32_t sum = 0;
        for (int d = -BG_RADIUS; d <= BG_RADIUS; d++) {
            int yy = d < 0 ? 0 : (d >= BG_SMALL ? BG_SMALL - 1 : d);
            sum += p[(size_t)yy * BG_SMALL + x];
        }
        for (int y = 0; y < BG_SMALL; y++) {
            s_row[y] = (sum + win / 2) / win;
            const int ya = y - BG_RADIUS;
            const int yb = y + BG_RADIUS + 1;
            sum -= p[(size_t)(ya < 0 ? 0 : ya) * BG_SMALL + x];
            sum += p[(size_t)(yb >= BG_SMALL ? BG_SMALL - 1 : yb) * BG_SMALL + x];
        }
        for (int y = 0; y < BG_SMALL; y++) {
            p[(size_t)y * BG_SMALL + x] = s_row[y];
        }
    }
}

_Static_assert(BG_SCALE * BG_SMALL == BG_SIZE && BG_SCALE % 2 == 1, "Expected odd integer scale");

static inline uint32_t sample_channel(const uint16_t *channel, int left, int right,
                                      int stride, int weight_x, int weight_y, uint32_t noise)
{
    const uint32_t top = channel[left] * (BG_SCALE - weight_x) + channel[right] * weight_x;
    const uint32_t bottom = channel[left + stride] * (BG_SCALE - weight_x) + channel[right + stride] * weight_x;
    const uint32_t value = top * (BG_SCALE - weight_y) + bottom * weight_y;
    return (value + noise) / (BG_UNIT * BG_SCALE * BG_SCALE);
}

static void upscale(uint16_t *dst)
{
    for (int row = 0; row < BG_SIZE; ++row) {
        const int source_y = row < BG_SCALE / 2 ? 0 : row - BG_SCALE / 2;
        const int top = source_y / BG_SCALE;
        const int stride = top < BG_SMALL - 1 ? BG_SMALL : 0;
        const int weight_y = source_y % BG_SCALE;
        const int offset = top * BG_SMALL;
        for (int col = 0; col < BG_SIZE; ++col) {
            const int source_x = col < BG_SCALE / 2 ? 0 : col - BG_SCALE / 2;
            const int left = source_x / BG_SCALE;
            const int right = left < BG_SMALL - 1 ? left + 1 : left;
            const int weight_x = source_x % BG_SCALE;
            const uint32_t phase = (col * 4400u + row * 383u) & 65535u;
            const uint32_t threshold = ((phase * 13598u) >> 8) & 65535u;
            const uint32_t noise = (threshold * (BG_UNIT * BG_SCALE * BG_SCALE)) >> 16;
            const uint32_t red = sample_channel(plane(0) + offset, left, right, stride, weight_x, weight_y, noise);
            const uint32_t green = sample_channel(plane(1) + offset, left, right, stride, weight_x, weight_y, noise);
            const uint32_t blue = sample_channel(plane(2) + offset, left, right, stride, weight_x, weight_y, noise);
            dst[row * BG_SIZE + col] = (red << 11) | (green << 5) | blue;
        }
    }
}

static void bg_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        const uint32_t gen = s_req_gen;
        const lv_image_dsc_t *cover = cover_art_get_cover_dsc();
        if (cover == NULL || cover->data == NULL) {
            continue;
        }
        if (cover->header.w < 16 || cover->header.h < 16) {
            continue;
        }

        /* 写"没在显示"的那一块：界面此刻可能还挂着上一张模糊图 */
        const int dst_idx = (s_ready_idx == 0) ? 1 : 0;
        uint16_t *dst = s_buf[dst_idx];
        if (dst == NULL) {
            continue;
        }

        const int64_t t0 = esp_timer_get_time();
        downscale_planes((const uint16_t *)cover->data, cover->header.w, cover->header.h,
                         (int)cover->header.w);
        for (int c = 0; c < 3; c++) {
            for (int i = 0; i < BG_PASSES; i++) {
                box_h(plane(c));
                box_v(plane(c));
            }
        }
        upscale(dst);

        /* ① C2M：把 CPU1 的脏行写回 PSRAM（少了这步，CPU0 读到写了一半的行 → 横向怪线）
         * ② IPC 到 CPU0 做 M2C：作废读方的旧行
         * ③ 之后才把描述符换过去 */
        esp_cache_msync(dst, bg_bytes(), ESP_CACHE_MSYNC_FLAG_DIR_C2M);
        esp_ipc_call_blocking(0, invalidate_on_ui_core, dst);

        if (gen == s_req_gen) {
            s_ready_idx = dst_idx;
            s_done_gen = gen;
        }
        ESP_LOGI(TAG, "歌词背景高斯模糊就绪：%dx%d → %dx%d，%d 遍盒式（半径 %d），%d ms",
                 (int)cover->header.w, (int)cover->header.h, BG_SIZE, BG_SIZE,
                 BG_PASSES, BG_RADIUS, (int)((esp_timer_get_time() - t0) / 1000));
    }
}

static bool ensure_buffers(void)
{
    if (s_buf[0] != NULL && s_buf[1] != NULL && s_plane != NULL && s_row != NULL) {
        return true;
    }
    /* 必须 64 字节对齐：esp_cache_msync 对非 cache-line 对齐的地址直接报错返回，
       那样"跨核失效"其实没生效，CPU0 可能读到上一张封面的旧像素。
       之前用 heap_caps_malloc 拿到 0x50641884，就被拒了。 */
    if (s_buf[0] == NULL) {
        s_buf[0] = (uint16_t *)heap_caps_aligned_alloc(64, bg_bytes(),
                                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_buf[1] == NULL) {
        s_buf[1] = (uint16_t *)heap_caps_aligned_alloc(64, bg_bytes(),
                                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_plane == NULL) {
        s_plane = heap_caps_malloc((size_t)BG_SMALL * BG_SMALL * 3 * sizeof(*s_plane),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_row == NULL) {
        s_row = heap_caps_malloc(BG_SMALL * sizeof(*s_row), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_buf[0] == NULL || s_buf[1] == NULL || s_plane == NULL || s_row == NULL) {
        ESP_LOGW(TAG, "背景缓冲分配失败，继续显示原封面");
        return false;
    }

    /* 描述符只在这里填一次：之后换图只切换"用哪一个描述符"，绝不 memset（LVGL 只存指针） */
    for (int i = 0; i < 2; i++) {
        memset(&s_dsc[i], 0, sizeof(s_dsc[i]));
        s_dsc[i].header.cf = LV_IMG_CF_TRUE_COLOR;
        s_dsc[i].header.w = BG_SIZE;
        s_dsc[i].header.h = BG_SIZE;
        s_dsc[i].data_size = (uint32_t)((size_t)BG_SIZE * BG_SIZE * 2);
        s_dsc[i].data = (const uint8_t *)s_buf[i];
    }
    return true;
}

static void ensure_task(void)
{
    if (s_task != NULL) {
        return;
    }
    if (xTaskCreatePinnedToCoreWithCaps(bg_task, "lyrics_bg", BG_TASK_STACK, NULL, BG_TASK_PRIO,
                                        &s_task, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGW(TAG, "背景任务创建失败");
        s_task = NULL;
    }
}

const lv_image_dsc_t *lyrics_bg_get(void)
{
    const uint32_t gen = cover_art_get_cover_gen();
    if (gen == 0) {
        return NULL; /* 还没有封面 */
    }
    if (s_done_gen == gen && s_ready_idx >= 0) {
        return &s_dsc[s_ready_idx];
    }
    if (!ensure_buffers()) {
        return NULL;
    }
    if (s_req_gen != gen) {
        s_req_gen = gen;
        ensure_task();
        kick_task();
    }
    return NULL;
}

void lyrics_bg_reset(void)
{
    /* 只丢"已经算出来的那一代"，让下次 get 按新封面重新排队；
       不撤销正在跑的那次转码（它写完会自然被 gen 判断丢弃）。 */
    s_done_gen = 0;
}
