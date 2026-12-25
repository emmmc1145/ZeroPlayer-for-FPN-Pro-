#pragma once

#include "esp_a2dp_api.h"

bool bt_encoder_start(const esp_a2d_mcc_t *codec, esp_a2d_conn_hdl_t handle, uint16_t mtu);
void bt_encoder_stop(void);
void bt_encoder_suspend(void);
bool bt_encoder_stalled(void);
bool bt_encoder_pump(void);
