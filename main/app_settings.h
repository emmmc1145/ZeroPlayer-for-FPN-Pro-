#pragma once
#include "esp_err.h"

// Caller holds the LVGL lock while snapshotting live settings.
esp_err_t app_settings_save_locked(void);
