#include "core/music/spectrum.h"
#include "usb_audio.h"
#include "core/music/volume_control.h"
#include "audio/audio_out.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tusb.h"
#include <stdatomic.h>

#define TAG "usb_audio"
#define CLOCK_ID 4
#define FEATURE_ID 2
#define MASTER_CONTROLS ((AUDIO20_CTRL_RW << AUDIO20_FEATURE_UNIT_CTRL_MUTE_POS) | (AUDIO20_CTRL_RW << AUDIO20_FEATURE_UNIT_CTRL_VOLUME_POS))
#define VOL_STEP_Q8 128
#define VOL_MIN_Q8 (-USB_AUDIO_VOLUME_STEPS * VOL_STEP_Q8)
#define FRAME_BYTES 6
#define TARGET_BYTES (CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ / 2)
#define AC_ENTITIES (TUD_AUDIO20_DESC_CLK_SRC_LEN + TUD_AUDIO20_DESC_INPUT_TERM_LEN + TUD_AUDIO20_DESC_OUTPUT_TERM_LEN + TUD_AUDIO20_DESC_FEATURE_UNIT_LEN(2))
#define TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_AUDIO20_SPEAKER_MONO_FB_DESC_LEN - TUD_AUDIO20_DESC_FEATURE_UNIT_LEN(1) + TUD_AUDIO20_DESC_FEATURE_UNIT_LEN(2))

// One read-only clock per boot. Packed little-endian 24-bit stereo, explicit
// asynchronous feedback. Reserve one extra sample frame per USB interval.
#define SPEAKER_CONFIG(packet, fb_interval) \
    TUD_CONFIG_DESCRIPTOR(1, 2, 0, TOTAL_LEN, 0, 100), \
    TUD_AUDIO20_DESC_IAD(0, 2, 0), \
    TUD_AUDIO20_DESC_STD_AC(0, 0, 2), \
    TUD_AUDIO20_DESC_CS_AC(0x0200, AUDIO20_FUNC_DESKTOP_SPEAKER, AC_ENTITIES, 0), \
    TUD_AUDIO20_DESC_CLK_SRC(CLOCK_ID, AUDIO20_CLOCK_SOURCE_ATT_INT_FIX_CLK, (AUDIO20_CTRL_R | (AUDIO20_CTRL_R << AUDIO20_CLOCK_SOURCE_CTRL_CLK_VAL_POS)), 0, 0), \
    TUD_AUDIO20_DESC_INPUT_TERM(1, AUDIO_TERM_TYPE_USB_STREAMING, 0, CLOCK_ID, 2, 3, 0, 0, 0), \
    TUD_AUDIO20_DESC_FEATURE_UNIT(FEATURE_ID, 1, 0, MASTER_CONTROLS, 0, 0), \
    TUD_AUDIO20_DESC_OUTPUT_TERM(3, AUDIO_TERM_TYPE_OUT_DESKTOP_SPEAKER, 0, FEATURE_ID, CLOCK_ID, 0, 0), \
    TUD_AUDIO20_DESC_STD_AS_INT(1, 0, 0, 0), \
    TUD_AUDIO20_DESC_STD_AS_INT(1, 1, 2, 0), \
    TUD_AUDIO20_DESC_CS_AS_INT(1, 0, AUDIO20_FORMAT_TYPE_I, AUDIO20_DATA_FORMAT_TYPE_I_PCM, 2, 3, 0), \
    TUD_AUDIO20_DESC_TYPE_I_FORMAT(3, 24), \
    TUD_AUDIO20_DESC_STD_AS_ISO_EP(0x01, 0x05, packet, 1), \
    TUD_AUDIO20_DESC_CS_AS_ISO_EP(0, 0, 0, 0), \
    TUD_AUDIO20_DESC_STD_AS_ISO_FB_EP(0x81, 4, fb_interval)

// Windows caches the mix format per endpoint. Each fixed clock needs a
// stable identity and a matching maximum packet size at both bus speeds.
typedef struct {
    uint16_t pid;
    const char *name;
    uint8_t fs[TOTAL_LEN], hs[TOTAL_LEN];
} audio_profile_t;

#define PROFILE(pid, label, fs_frames, hs_frames) {pid, "FakePod S31 USB Audio " label, \
    {SPEAKER_CONFIG((fs_frames) * FRAME_BYTES, 1)}, {SPEAKER_CONFIG((hs_frames) * FRAME_BYTES, 4)}}
static const audio_profile_t profiles[] = {
    PROFILE(0x4030, "48 kHz", 49, 7),
    PROFILE(0x4031, "88.2 kHz", 90, 13),
    PROFILE(0x4032, "96 kHz", 97, 13),
};

static tusb_desc_device_t device = {
    .bLength = sizeof(device), .bDescriptorType = TUSB_DESC_DEVICE, .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC, .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD, .bMaxPacketSize0 = 64,
    .idVendor = TINYUSB_ESPRESSIF_VID, .bcdDevice = 0x0102,
    .iManufacturer = 1, .iProduct = 2, .bNumConfigurations = 1,
};
static const tusb_desc_device_qualifier_t qualifier = {
    .bLength = sizeof(qualifier), .bDescriptorType = TUSB_DESC_DEVICE_QUALIFIER, .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC, .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD, .bMaxPacketSize0 = 64, .bNumConfigurations = 1,
};
static const char *strings[] = {"\x09\x04", "FakePod", NULL};
static uint32_t rate;
static atomic_bool attached, active;
static atomic_uint generation, last_pcm, last_signal;
static uint32_t nominal_feedback(void);

static bool supported(uint32_t hz)
{
    return hz == 48000 || hz == 88200 || hz == 96000;
}

uint32_t usb_audio_rate(void)
{
    if (rate) return rate;
    nvs_handle_t h;
    uint32_t hz = 0;
    if (nvs_open("ui", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u32(h, "uac_rate", &hz) != ESP_OK) hz = 0;
        nvs_close(h);
    }
    return rate = supported(hz) ? hz : 48000;
}

esp_err_t usb_audio_save_rate(uint32_t hz)
{
    if (!supported(hz)) return ESP_ERR_INVALID_ARG;
    nvs_handle_t h;
    esp_err_t err = nvs_open("ui", NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u32(h, "uac_rate", hz);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) rate = hz;
    return err;
}

bool usb_audio_streaming(void) { return active; }
const char *usb_audio_status(void)
{
    if (!active) return attached ? "Connected" : "Connect USB";
    uint32_t now = xTaskGetTickCount();
    uint32_t pcm = last_pcm, signal = last_signal;
    if (!pcm || now - pcm > pdMS_TO_TICKS(500)) return "No PCM";
    return signal && now - signal <= pdMS_TO_TICKS(500) ? "Playing" : "Silent PCM";
}
bool usb_audio_attached(void) { return attached; }

static void device_event(tinyusb_event_t *event, void *arg)
{
    if (event->id == TINYUSB_EVENT_ATTACHED) {
        attached = true;
        // TinyUSB queues its first feedback transfer before the alt-setting callback.
        tud_audio_n_fb_set(0, nominal_feedback());
    }
    if (event->id == TINYUSB_EVENT_DETACHED) {
        attached = active = false;
        generation++;
    }
}

// Master channel only. Control requests run serially in the TinyUSB task.
static atomic_int volume_q8;
static atomic_uint host_volume_revision;

unsigned usb_audio_volume_position(void)
{
    return USB_AUDIO_VOLUME_STEPS + atomic_load(&volume_q8) / VOL_STEP_Q8;
}
unsigned usb_audio_volume_revision(void)
{
    return atomic_load(&host_volume_revision);
}

static uint8_t host_mute;

bool tud_audio_get_req_entity_cb(uint8_t port, const tusb_control_request_t *req)
{
    if (req->wIndex == (FEATURE_ID << 8)) {
        if (req->wValue == (AUDIO20_FU_CTRL_MUTE << 8) && req->bRequest == AUDIO20_CS_REQ_CUR)
            return tud_audio_buffer_and_schedule_control_xfer(port, req, &host_mute, 1);
        if (req->wValue != (AUDIO20_FU_CTRL_VOLUME << 8)) return false;
        if (req->bRequest == AUDIO20_CS_REQ_CUR) {
            int16_t value = atomic_load(&volume_q8);
            return tud_audio_buffer_and_schedule_control_xfer(port, req, &value, sizeof(value));
        }
        if (req->bRequest == AUDIO20_CS_REQ_RANGE) {
            int16_t range[] = {1, VOL_MIN_Q8, 0, VOL_STEP_Q8};
            return tud_audio_buffer_and_schedule_control_xfer(port, req, range, sizeof(range));
        }
        return false;
    }
    if (req->wIndex != CLOCK_ID << 8) return false;
    if (req->wValue == AUDIO20_CS_CTRL_CLK_VALID << 8 && req->bRequest == AUDIO20_CS_REQ_CUR) {
        uint8_t valid = 1;
        return tud_audio_buffer_and_schedule_control_xfer(port, req, &valid, sizeof(valid));
    }
    if (req->wValue != AUDIO20_CS_CTRL_SAM_FREQ << 8) return false;
    if (req->bRequest == AUDIO20_CS_REQ_CUR)
        return tud_audio_buffer_and_schedule_control_xfer(port, req, &rate, sizeof(rate));
    if (req->bRequest == AUDIO20_CS_REQ_RANGE) {
        struct __attribute__((packed)) { uint16_t count; uint32_t min, max, res; } range = {1, rate, rate, 0};
        return tud_audio_buffer_and_schedule_control_xfer(port, req, &range, sizeof(range));
    }
    return false;
}

// Some hosts reassert the selected rate even for a fixed clock.
bool tud_audio_set_req_entity_cb(uint8_t port, const tusb_control_request_t *req, uint8_t *data)
{
    if (req->wIndex == (FEATURE_ID << 8) && req->bRequest == AUDIO20_CS_REQ_CUR) {
        int old_value = atomic_load(&volume_q8);
        uint8_t old_mute = host_mute;
        if (req->wValue == (AUDIO20_FU_CTRL_MUTE << 8) && req->wLength == 1) {
            host_mute = !!data[0];
        } else if (req->wValue == (AUDIO20_FU_CTRL_VOLUME << 8) && req->wLength == 2) {
            int v = (int16_t)tu_unaligned_read16(data);
            if (v > 0) v = 0;
            if (v < VOL_MIN_Q8) v = VOL_MIN_Q8;
            atomic_store(&volume_q8, -((-v + VOL_STEP_Q8/2) / VOL_STEP_Q8) * VOL_STEP_Q8);
        } else return false;
        int value = atomic_load(&volume_q8);
        volume_control_usb_set(-value / VOL_STEP_Q8, host_mute || value == VOL_MIN_Q8);
        if (value != old_value || host_mute != old_mute)
            atomic_fetch_add(&host_volume_revision, 1);
        return true;
    }
    return req->wIndex == CLOCK_ID << 8 && req->wValue == AUDIO20_CS_CTRL_SAM_FREQ << 8 &&
           req->bRequest == AUDIO20_CS_REQ_CUR && req->wLength == sizeof(rate) &&
           tu_unaligned_read32(data) == rate;
}

bool tud_audio_set_itf_cb(uint8_t port, const tusb_control_request_t *req)
{
    if (req->wIndex == 1) {
        generation++;
        last_pcm = last_signal = 0;
        if (!req->wValue) tud_audio_n_fb_set(0, nominal_feedback());
        active = req->wValue == 1;
    }
    return true;
}

bool tud_audio_set_itf_close_ep_cb(uint8_t port, const tusb_control_request_t *req)
{
    active = false;
    generation++;
    return true;
}

static uint32_t nominal_feedback(void)
{
    unsigned div = tud_speed_get() == TUSB_SPEED_HIGH ? 8000 : 1000;
    return (((uint64_t)rate << 16) + div / 2) / div;
}

void tud_audio_feedback_params_cb(uint8_t id, uint8_t alt, audio_feedback_params_t *params)
{
    params->sample_freq = rate;
    params->method = AUDIO_FEEDBACK_METHOD_DISABLED; // Worker supplies 16.16 feedback.
    tud_audio_n_fb_set(id, nominal_feedback());
}

static void render(void *arg)
{
    uint8_t pcm[96 * FRAME_BYTES];
    uint32_t slots[96 * 2];
    unsigned session = 0;
    bool primed = false;
    int32_t avg = 0;
    for (;;) {
        if (!active) {
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        if (session != generation) {
            session = generation;
            primed = false;
            avg = 0;
        }
        unsigned bytes = tud_audio_available();
        if (!primed && bytes < TARGET_BYTES) {
            vTaskDelay(1);
            continue;
        }
        primed = true;
        // Smooth the queue error and steer host pacing within +/-1000 ppm.
        // Keep fractional precision even at 88.2 kHz on high speed USB.
        avg += ((int32_t)bytes - (int32_t)TARGET_BYTES - avg) / 32;
        int32_t nominal = nominal_feedback();
        int32_t correction = (int64_t)nominal * avg / (1000 * TARGET_BYTES);
        tud_audio_n_fb_set(0, nominal - correction);
        if (bytes < FRAME_BYTES) {
            primed = false;
            avg = 0;
            tud_audio_n_fb_set(0, nominal);
            vTaskDelay(1);
            continue;
        }
        unsigned n = bytes > sizeof(pcm) ? sizeof(pcm) : bytes - bytes % FRAME_BYTES;
        n = tud_audio_read(pcm, n);
        if (session != generation || !active || !n || n % FRAME_BYTES) continue;
        uint32_t signal = 0;
        for (unsigned i = 0; i < n / 3; ++i) {
            const uint8_t *p = pcm + i * 3;
            slots[i] = ((uint32_t)p[2] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[0] << 8);
            signal |= slots[i];
        }
        size_t written;
        esp_err_t err = i2s_channel_write(audio_out_get_i2s(), slots, n / 3 * 4, &written, 30);
        if (err != ESP_OK || written != n / 3 * 4) {
            ESP_LOGW(TAG, "I2S short write: %s", esp_err_to_name(err));
            vTaskDelay(1);
        } else if (session == generation) {
            uint32_t now = xTaskGetTickCount();
            last_pcm = now;
            if (signal) last_signal = now;
            // Packed stereo PCM24 is already left-aligned in the I2S slots.
            spectrum_feed((const int32_t *)slots, n / FRAME_BYTES, rate, 2);
        }
    }
}

esp_err_t usb_audio_start(void)
{
    if (!audio_out_dac_ready()) return ESP_ERR_INVALID_STATE;
    i2s_chan_handle_t tx = audio_out_get_i2s();
    i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(usb_audio_rate());
    clk.clk_src = I2S_CLK_SRC_APLL;
    clk.mclk_multiple = I2S_MCLK_MULTIPLE_128;
    ESP_RETURN_ON_ERROR(i2s_channel_disable(tx), TAG, "stop");
    ESP_RETURN_ON_ERROR(i2s_channel_reconfig_std_clock(tx, &clk), TAG, "clock");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(tx), TAG, "enable");
    ESP_RETURN_ON_ERROR(audio_out_set_sample_rate(rate), TAG, "DAC");
    const audio_profile_t *profile = &profiles[rate == 96000 ? 2 : rate == 88200 ? 1 : 0];
    device.idProduct = profile->pid;
    strings[2] = profile->name;
    tinyusb_config_t cfg = TINYUSB_CONFIG_HIGH_SPEED(device_event, NULL);
    cfg.descriptor = (tinyusb_desc_config_t){
        .device = &device, .qualifier = &qualifier,
        .string = strings, .string_count = sizeof(strings) / sizeof(strings[0]),
        .full_speed_config = profile->fs, .high_speed_config = profile->hs,
    };
    ESP_RETURN_ON_ERROR(volume_control_usb_start(), TAG, "DAC volume");
    ESP_RETURN_ON_ERROR(tinyusb_driver_install(&cfg), TAG, "USB");
    if (xTaskCreatePinnedToCore(render, "uac_pcm", 4608, NULL, 12, NULL, 1) != pdPASS) {
        tinyusb_driver_uninstall();
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "UAC2 stereo 24-bit %u Hz", (unsigned)rate);
    return ESP_OK;
}
