#pragma once
#include <stdbool.h>
#include "esp_err.h"
typedef enum { BOOT_PLAYER, BOOT_DISK, BOOT_UAC, BOOT_BT_RECEIVER, BOOT_MODE_COUNT } boot_mode_t;
boot_mode_t boot_mode_get(void);
void usb_disk_load(void);
bool usb_disk_selected(void);
esp_err_t usb_disk_start(void);
void usb_disk_prepare_exit(void);
bool usb_disk_ejected(void);
unsigned usb_disk_take_bytes(void);
