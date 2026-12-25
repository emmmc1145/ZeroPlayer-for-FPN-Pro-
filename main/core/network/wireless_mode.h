#pragma once

#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    RADIO_FLIGHT = 0,
    RADIO_RF = 1,
} wireless_mode_t;

typedef enum {
    WIRELESS_WIFI = 1,
    WIRELESS_BT = 2,
} wireless_radio_t;

bool wireless_radio_enabled(wireless_radio_t radio);
esp_err_t wireless_radio_set(wireless_radio_t radio, bool enabled);

void wireless_mode_load(void);
wireless_mode_t wireless_mode_get(void);
esp_err_t wireless_mode_save(wireless_mode_t mode);

static inline bool wireless_enabled(void) { return wireless_mode_get() == RADIO_RF; }
