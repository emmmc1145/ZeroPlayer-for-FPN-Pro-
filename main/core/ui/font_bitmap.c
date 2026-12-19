#include "core/ui/font_bitmap.h"

#include <stdbool.h>
#include <stdio.h>

#include "core/hardware/sd_card.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "font_bitmap";

#ifndef CONFIG_FONT_BITMAP_PATH
#define CONFIG_FONT_BITMAP_PATH "/sdcard/fonts/ui26.bin"
#endif

/* lv_binfont_create() 走 lv_fs，需要给路径加盘符；
   sdkconfig 里 LV_FS_STDIO_LETTER = 65（'A'）、工作目录留空，
   所以 "A:/sdcard/fonts/ui26.bin" 就是 stdio 的 "/sdcard/fonts/ui26.bin"。 */
#define FONT_LVFS_PATH "A:" CONFIG_FONT_BITMAP_PATH

static lv_font_t *s_font;
static bool s_tried;

const lv_font_t *font_bitmap_get(void)
{
    if (s_font != NULL) {
        return s_font;
    }
    if (s_tried) {
        return NULL; /* 试过就不反复去开文件了 */
    }
    s_tried = true;

    if (!sd_card_is_mounted()) {
        ESP_LOGW(TAG, "SD 卡未挂载，位图字体不可用：%s", CONFIG_FONT_BITMAP_PATH);
        return NULL;
    }

    /* 一次性把字形位图全读进 PSRAM（2.06MB），不再按需从卡上取。
       8.4 用 lv_font_load()（lv_font_loader.c 读 lv_font_conv 的 bin 格式）。
       lv_fs 需要盘符：LV_FS_STDIO_LETTER = 65（'A'）、工作目录留空。 */
    const int64_t t0 = esp_timer_get_time();
    s_font = lv_font_load(FONT_LVFS_PATH);
    const int64_t ms = (esp_timer_get_time() - t0) / 1000;
    if (s_font == NULL) {
        ESP_LOGW(TAG, "位图字体加载失败：%s（把 fonts/ui26.bin 拷到卡上）", CONFIG_FONT_BITMAP_PATH);
        return NULL;
    }

    ESP_LOGI(TAG, "位图字体已加载：%s（行高 %d px，耗时 %lld ms）", CONFIG_FONT_BITMAP_PATH, (int)s_font->line_height, (long long)ms);

    /* 自检几个字形：cmap 坏了或缺字会在这里露馅（界面显示成空心方块） */
    static const uint32_t probe[] = { 0x002D /* - */, 0x00B7 /* · */, 0x2014 /* — */, 0x4E2D /* 中 */, 0x6B4C /* 歌 */, 0x266A /* ♪ */ };
    static const char *probe_name[] = { "-", "·", "—", "中", "歌", "♪" };
    for (int i = 0; i < 6; i++) {
        lv_font_glyph_dsc_t g;
        memset(&g, 0, sizeof(g));
        bool ok = lv_font_get_glyph_dsc(s_font, &g, probe[i], 0);
        ESP_LOGI(TAG, "  字形 %s（U+%04X）：%s，宽 %d", probe_name[i], (unsigned)probe[i],
                 ok ? "有" : "缺", ok ? (int)g.box_w : 0);
    }
    return s_font;
}

void font_bitmap_preload(void)
{
    (void)font_bitmap_get();
}

void font_bitmap_release(void)
{
    if (s_font != NULL) {
        lv_font_free(s_font);
        s_font = NULL;
    }
    s_tried = false;
}
