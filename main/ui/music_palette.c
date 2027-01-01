#include "ui/music_palette.h"
#include "esp_log.h"
#include "nvs.h"

static bool s_md3 = true;
static bool vinyl;

bool music_vinyl(void) { return vinyl; }

bool music_set_vinyl(bool enabled)
{
    nvs_handle_t h;
    if (nvs_open("ui", NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_u8(h, "vinyl", enabled) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (ok) vinyl = enabled;
    return ok;
}

bool music_theme_md3(void)
{
    return s_md3;
}

void music_theme_load(void)
{
    nvs_handle_t h;
    uint8_t value;
    if (nvs_open("ui", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "theme", &value) == ESP_OK && value <= 1)
            s_md3 = value != 0;
        vinyl = nvs_get_u8(h, "vinyl", &value) == ESP_OK && value == 1;
        nvs_close(h);
    }
    ESP_LOGI("theme", "loaded %s", s_md3 ? "MD3" : "Classic");
}

bool music_theme_set(bool md3)
{
    if (md3 == s_md3) return true;
    nvs_handle_t h;
    esp_err_t err = nvs_open("ui", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_u8(h, "theme", md3);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) {
        ESP_LOGE("theme", "save failed: %s", esp_err_to_name(err));
        return false;
    }
    s_md3 = md3;
    ESP_LOGI("theme", "saved %s", md3 ? "MD3" : "Classic");
    return true;
}
