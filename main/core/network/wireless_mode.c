#include "core/network/wireless_mode.h"
#include "esp_log.h"
#include "nvs.h"
#include <stdatomic.h>

static wireless_mode_t active_mode;
static atomic_uchar radios = WIRELESS_WIFI | WIRELESS_BT;

void wireless_mode_load(void)
{
    nvs_handle_t handle;
    uint8_t mode = RADIO_FLIGHT;
    esp_err_t err = nvs_open("ui", NVS_READONLY, &handle);
    if (err == ESP_OK) {
        err = nvs_get_u8(handle, "radio_mode", &mode);
        uint8_t saved;
        if (nvs_get_u8(handle, "radios", &saved) == ESP_OK) radios = saved & (WIRELESS_WIFI | WIRELESS_BT);
        nvs_close(handle);
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) active_mode = RADIO_RF;
    else if (err == ESP_OK && mode <= 3) active_mode = mode ? RADIO_RF : RADIO_FLIGHT;
    else ESP_LOGW("wireless", "Invalid mode, using flight mode: %s", esp_err_to_name(err));
    ESP_LOGI("wireless", "mode=%s Wi-Fi=%d BT=%d", wireless_enabled() ? "RF" : "flight",
             wireless_radio_enabled(WIRELESS_WIFI), wireless_radio_enabled(WIRELESS_BT));
}

bool wireless_radio_enabled(wireless_radio_t radio)
{
    return wireless_enabled() && (atomic_load(&radios) & radio);
}

wireless_mode_t wireless_mode_get(void)
{
    return active_mode;
}

static esp_err_t save_value(const char *key, uint8_t value)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("ui", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(handle, key, value);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

esp_err_t wireless_mode_save(wireless_mode_t mode)
{
    if ((unsigned)mode > RADIO_RF) return ESP_ERR_INVALID_ARG;
    esp_err_t err = save_value("radios", atomic_load(&radios));
    return err == ESP_OK ? save_value("radio_mode", mode) : err;
}

esp_err_t wireless_radio_set(wireless_radio_t radio, bool enabled)
{
    if (!wireless_enabled()) return ESP_ERR_INVALID_STATE;
    if (radio != WIRELESS_WIFI && radio != WIRELESS_BT) return ESP_ERR_INVALID_ARG;
    uint8_t mask = atomic_load(&radios);
    uint8_t next = enabled ? mask | radio : mask & ~radio;
    if (next == mask) return ESP_OK;
    esp_err_t err = save_value("radios", next);
    if (err == ESP_OK) atomic_store(&radios, next);
    return err;
}
