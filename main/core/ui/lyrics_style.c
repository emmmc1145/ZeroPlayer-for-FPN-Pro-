/**
 * @file lyrics_style.c
 * @brief 歌词背景样式的 NVS 读写（见 lyrics_style.h）
 */
#include "core/ui/lyrics_style.h"

#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "lyrics_style";

#define NVS_NS  "ui"
#define NVS_KEY "lbg_v2"

static lyrics_style_t s_style = LYRICS_STYLE_BLACK;

static bool valid(int v)
{
    return v >= (int)LYRICS_STYLE_BLUR && v <= (int)LYRICS_STYLE_BLACK;
}

void lyrics_style_init(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, NVS_KEY, &v) != ESP_OK || !valid(v)) {
            v = (uint8_t)LYRICS_STYLE_BLACK;
        }
        nvs_close(h);
    } else {
        v = (uint8_t)LYRICS_STYLE_BLACK;
    }
    s_style = (lyrics_style_t)v;
    ESP_LOGI(TAG, "歌词背景样式：%s", lyrics_style_name(s_style));
}

lyrics_style_t lyrics_style_get(void)
{
    return s_style;
}

void lyrics_style_set(lyrics_style_t style)
{
    if (!valid((int)style)) {
        style = LYRICS_STYLE_BLACK;
    }
    if (style == s_style) {
        return;
    }
    s_style = style;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_u8(h, NVS_KEY, (uint8_t)style) == ESP_OK) {
            (void)nvs_commit(h);
        }
        nvs_close(h);
    }
    ESP_LOGI(TAG, "歌词背景样式改为：%s", lyrics_style_name(style));
}

const char *lyrics_style_name(lyrics_style_t style)
{
    switch (style) {
    case LYRICS_STYLE_SCRIM:
        return "黑色遮罩";
    case LYRICS_STYLE_BLACK:
        return "纯黑";
    case LYRICS_STYLE_BLUR:
    default:
        return "高斯模糊";
    }
}
