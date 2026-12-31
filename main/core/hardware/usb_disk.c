#include "usb_disk.h"
#include "sd_card.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"
#include "tusb.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include <stdatomic.h>

static sdmmc_card_t card;
static tinyusb_msc_storage_handle_t storage;
static atomic_bool ejected, busy, leaving;
static atomic_uint bytes;
static boot_mode_t selected;
boot_mode_t boot_mode_get(void) { return selected; }

bool usb_disk_selected(void)
{
    return selected == BOOT_DISK;
}

void usb_disk_load(void)
{
    nvs_handle_t h;
    uint8_t mode = 0;
    if (nvs_open("ui", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "boot_mode", &mode) == ESP_OK && mode < BOOT_MODE_COUNT)
            selected = (boot_mode_t)mode;
        nvs_close(h);
    }
}

void usb_disk_prepare_exit(void)
{
    // Reject new requests and let the current synchronous SD operation finish.
    atomic_store(&leaving, true);
    while (atomic_load(&busy)) vTaskDelay(1);
}

unsigned usb_disk_take_bytes(void) { return atomic_exchange(&bytes, 0); }
bool usb_disk_ejected(void) { return atomic_load(&ejected); }

static void device_event(tinyusb_event_t *event, void *arg)
{
    if (event->id == TINYUSB_EVENT_ATTACHED) {
        atomic_store(&ejected, false);
    }
}

// TinyUSB serializes MSC commands. Finish writes on the card before acknowledging
// them so the host's eject also acts as a barrier for switching modes.
bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
    if (!lun && !atomic_load(&ejected) && !atomic_load(&leaving)) return true;
    tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3a, 0);
    return false;
}

bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power, bool start, bool eject)
{
    if (eject) atomic_store(&ejected, !start);
    return true;
}

static int32_t transfer(uint8_t lun, uint32_t lba, uint32_t offset, void *data, uint32_t size, bool write)
{
    atomic_store(&busy, true);
    int32_t result = -1;
    uint64_t sector = (uint64_t)lba + offset / 512;
    if (!tud_msc_test_unit_ready_cb(lun)) goto done;
    if ((offset | size) % 512 || sector + size / 512 > card.csd.capacity) {
        tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0);
        goto done;
    }
    esp_err_t err = write ? sdmmc_write_sectors(&card, data, sector, size / 512)
                          : sdmmc_read_sectors(&card, data, sector, size / 512);
    if (err == ESP_OK) {
        atomic_fetch_add(&bytes, size);
        result = size;
    } else {
        tud_msc_set_sense(lun, SCSI_SENSE_MEDIUM_ERROR, write ? 0x0c : 0x11, 0);
    }
done:
    atomic_store(&busy, false);
    return result;
}

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buf, uint32_t n)
{
    return transfer(lun, lba, offset, buf, n, false);
}
int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buf, uint32_t n)
{
    return transfer(lun, lba, offset, buf, n, true);
}

esp_err_t usb_disk_start(void)
{
    esp_err_t err = sd_card_raw_init(&card);
    if (err != ESP_OK) return err;
    if (card.csd.sector_size != 512) return ESP_ERR_NOT_SUPPORTED;
    tinyusb_msc_driver_config_t driver = { .user_flags.auto_mount_off = 1 };
    err = tinyusb_msc_install_driver(&driver);
    if (err != ESP_OK) return err;
    tinyusb_msc_storage_config_t medium = {
        .medium.card = &card, .mount_point = TINYUSB_MSC_STORAGE_MOUNT_USB
    };
    err = tinyusb_msc_new_storage_sdmmc(&medium, &storage);
    if (err != ESP_OK) return err;
    tinyusb_config_t config = TINYUSB_CONFIG_HIGH_SPEED(device_event, NULL);
    return tinyusb_driver_install(&config);
}
