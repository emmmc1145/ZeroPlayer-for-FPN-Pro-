#include "core/ui/glyph_prewarm.h"

#include <stdio.h>
#include <string.h>

#include "core/music/music_player.h"
#include "core/ui/font_ttf.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"

#if LVGL_VERSION_MAJOR < 9
/* LVGL 8.4 的 FreeType 字形缓存是内部 RAM 里的 FTC 缓存（预算 48KB，见 font_ttf.c）。
 * 把全部曲名预热进去只会把缓存反复逐出，还长期占着内部 RAM，挤掉解码任务栈 /
 * I2S DMA 描述符 / SD DMA 缓冲 → "连续切歌后解码失败"。8.4 下改为按需光栅化。 */
void glyph_prewarm_start(void)
{
}

void glyph_prewarm_cancel(void)
{
}

bool glyph_prewarm_busy(void)
{
    return false;
}
#else

static const char *TAG = "prewarm";

/* 上限：64 首 + 16 个目录的余量，够用又不至于吃内存 */
#define GL_PREWARM_MAX_NAMES 128
#define GL_PREWARM_NAME_LEN  64
#define GL_TICK_MS           20   /* 20ms 一拍 */
#define GL_GLYPHS_PER_TICK   3    /* 3 × 8ms ≈ 25ms，低于一帧 30ms */

static char (*s_names)[GL_PREWARM_NAME_LEN];
static int s_name_count;
static int s_name_cur;
static int s_off;
static int s_done_names;
static lv_timer_t *s_timer;

static void names_free(void)
{
    if (s_names != NULL) {
        heap_caps_free(s_names);
        s_names = NULL;
    }
    s_name_count = 0;
    s_name_cur = 0;
    s_off = 0;
}

/** 把一个名字拷进快照（超长截断，不切半个 UTF-8 字符） */
static void copy_name(int slot, const char *src)
{
    if (slot < 0 || slot >= GL_PREWARM_MAX_NAMES || src == NULL) {
        return;
    }
    size_t n = strlen(src);
    if (n >= GL_PREWARM_NAME_LEN) {
        n = GL_PREWARM_NAME_LEN - 1;
        /* 退到 UTF-8 字符边界：0b10xxxxxx 是续字节 */
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(s_names[slot], src, n);
    s_names[slot][n] = '\0';
}

/** 把曲目名与目录名拷成快照（PSRAM，不占内部 RAM） */
static bool snapshot_names(void)
{
    s_names = heap_caps_malloc((size_t)GL_PREWARM_MAX_NAMES * GL_PREWARM_NAME_LEN,
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_names == NULL) {
        ESP_LOGW(TAG, "快照内存不足，跳过预热");
        return false;
    }

    int n = 0;
    const int tracks = music_player_track_count();
    for (int i = 0; i < tracks && n < GL_PREWARM_MAX_NAMES; i++) {
        copy_name(n++, music_player_track_name(i));
    }
    const int folders = music_player_folder_count();
    for (int i = 0; i < folders && n < GL_PREWARM_MAX_NAMES; i++) {
        copy_name(n++, music_player_folder_name(i));
    }
    /* 列表里的固定文案也一起热掉 */
    if (n < GL_PREWARM_MAX_NAMES) {
        copy_name(n++, "root");
    }
    if (n < GL_PREWARM_MAX_NAMES) {
        copy_name(n++, "← 返回文件夹");
    }

    s_name_count = n;
    s_name_cur = 0;
    s_off = 0;
    s_done_names = 0;
    ESP_LOGI(TAG, "字形预热开始：%d 个名字", s_name_count);
    return true;
}

static void timer_delete(void)
{
    if (s_timer != NULL) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
}

static void tick_cb(lv_timer_t *t)
{
    if (s_names == NULL || s_name_cur >= s_name_count) {
        ESP_LOGI(TAG, "字形预热完成：%d 个名字", s_done_names);
        timer_delete();
        names_free();
        return;
    }

    const char *text = s_names[s_name_cur];
    /* 返回吃掉的字节数；0 表示这个字串热完了（或字体没加载） */
    const int used = font_ttf_prewarm(text + s_off, GL_GLYPHS_PER_TICK);
    if (used > 0) {
        s_off += used;
        return;
    }

    /* 这个名字热完，换下一个 */
    s_off = 0;
    s_name_cur++;
    s_done_names++;
    if ((s_done_names % 16) == 0) {
        ESP_LOGD(TAG, "已热 %d/%d 个名字", s_done_names, s_name_count);
    }
    (void)t;
}

void glyph_prewarm_start(void)
{
    if (s_timer != NULL) {
        return;   /* 已经在跑 */
    }
    if (font_ttf_get() == NULL) {
        return;   /* 没有 TTF（卡上没字体），没什么可热的 */
    }
    if (!snapshot_names()) {
        return;
    }
    s_timer = lv_timer_create(tick_cb, GL_TICK_MS, NULL);
}

void glyph_prewarm_cancel(void)
{
    timer_delete();
    names_free();
}

bool glyph_prewarm_busy(void)
{
    return (s_timer != NULL);
}

#endif /* LVGL_VERSION_MAJOR >= 9 */
