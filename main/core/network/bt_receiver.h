#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define BT_RECORD_ART_SIZE 152
typedef struct {
    bool connected, playing, controls, failed;
    uint32_t track;
    char title[128], artist[96];
} bt_receiver_view_t;
typedef enum { BT_RX_PREV, BT_RX_PLAY_PAUSE, BT_RX_NEXT } bt_receiver_key_t;

esp_err_t bt_receiver_start(void);
void bt_receiver_view(bt_receiver_view_t *view);
void bt_receiver_key(bt_receiver_key_t key);
// Transfers ownership of a circular RGB565 + alpha image to the UI.
uint8_t *bt_receiver_take_art(uint32_t *track);
