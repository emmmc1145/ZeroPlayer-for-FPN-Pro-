#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

uint32_t usb_audio_rate(void);
esp_err_t usb_audio_save_rate(uint32_t hz);
esp_err_t usb_audio_start(void);
bool usb_audio_streaming(void);
bool usb_audio_attached(void);

// Host slider position in 0.5 dB steps above the minimum, independent of mute.
#define USB_AUDIO_VOLUME_STEPS 192
unsigned usb_audio_volume_position(void);
unsigned usb_audio_volume_revision(void);
const char *usb_audio_status(void);
