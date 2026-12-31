#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

uint32_t usb_audio_rate(void);
esp_err_t usb_audio_save_rate(uint32_t hz);
esp_err_t usb_audio_start(void);
bool usb_audio_streaming(void);
bool usb_audio_attached(void);

const char *usb_audio_status(void);
