#include "core/network/bt_music.h"
#include "core/network/wireless_mode.h"
#include "core/network/bt_encoder.h"
#include "core/hardware/audio/cs43131.h"
#include "esp_heap_caps.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_avrc_api.h"
#include "core/music/music_player.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

typedef enum {
    POWER_ON, POWER_OFF, SCAN, SCAN_DONE, CONNECT, STOP, SWITCH_CODEC, PROFILE_READY, SEP_READY,
    LINK_UP, LINK_DOWN, CONFIGURED, STARTED, SUSPENDED, READY, AUTO_CONNECT, TOGGLE_AUTO
} event_type_t;

typedef struct {
    event_type_t type;
    union {
        bt_music_device_t device;
        esp_a2d_mcc_t codec;
        struct { uint16_t handle, mtu; } link;
        bool success;
    };
} event_t;

#define JACK_POLL_US 100000

static const char *TAG = "bt_music";
static QueueHandle_t s_events;
static atomic_bool s_shutting_down, s_profile_down;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bt_music_view_t s_view;
static atomic_int s_preference = -1;
static bt_music_device_t s_target;
static bool s_initialized, s_reconnect, s_failed;
static bool s_started, s_fallback, s_audio_error;
static bool s_jack_clear, s_jack_suspending;
static int64_t s_next_jack_poll;
static bool s_recovering;
static unsigned s_recoveries;
static int64_t s_last_recovery;
static int s_pending;
static uint16_t s_handle, s_mtu;
static esp_a2d_mcc_t s_codec;
static int64_t s_since, s_retry;
static bool s_automatic, s_direct, s_cancelled;
static unsigned s_attempts;
static int64_t s_next_connect;
static bool ensure_worker(void);

static void state(bt_music_state_t value)
{
    portENTER_CRITICAL(&s_lock);
    s_view.state = value;
    s_view.revision++;
    s_view.aac = s_codec.type == ESP_A2D_MCT_M24;
    s_view.audio_error = s_audio_error;
    s_view.fallback = s_fallback;
    s_view.peer = s_target;
    s_view.automatic = s_automatic;
    portEXIT_CRITICAL(&s_lock);
    s_since = esp_timer_get_time();
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGI(TAG, "state %d, internal free %u, largest %u, minimum %u", value,
             (unsigned)heap_caps_get_free_size(caps),
             (unsigned)heap_caps_get_largest_free_block(caps),
             (unsigned)heap_caps_get_minimum_free_size(caps));
}

void bt_music_snapshot(bt_music_view_t *view)
{
    portENTER_CRITICAL(&s_lock);
    *view = s_view;
    portEXIT_CRITICAL(&s_lock);
}

static bool post(event_t event)
{
    return s_events && xQueueSend(s_events, &event, 0) == pdTRUE;
}

bool bt_music_restore(void)
{
    if (!wireless_radio_enabled(WIRELESS_BT) || s_shutting_down) return false;
    nvs_handle_t handle;
    uint8_t enabled = 1;
    bt_music_device_t saved[BT_SAVED_DEVICES] = {0};
    size_t size = sizeof(saved);
    if (nvs_open("ui", NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_u8(handle, "bt_auto", &enabled);
        if (nvs_get_blob(handle, "bt_peers_v1", saved, &size) != ESP_OK ||
            size > sizeof(saved) || size % sizeof(saved[0])) size = 0;
        nvs_close(handle);
    } else size = 0;
    for (unsigned index = 0; index < size / sizeof(saved[0]); index++)
        saved[index].name[sizeof(saved[index].name) - 1] = 0;
    portENTER_CRITICAL(&s_lock);
    s_view.auto_connect = enabled != 0;
    s_view.saved_count = size / sizeof(saved[0]);
    memcpy(s_view.saved, saved, size);
    s_view.revision++;
    portEXIT_CRITICAL(&s_lock);
    return ensure_worker() && post((event_t){.type = size && enabled ? AUTO_CONNECT : POWER_ON});
}

bool bt_music_shutting_down(void)
{
    return atomic_load(&s_shutting_down);
}

bool bt_music_set_enabled(bool enabled)
{
    if (s_shutting_down || wireless_radio_set(WIRELESS_BT, enabled) != ESP_OK) return false;
    if (enabled) {
        if (bt_music_restore()) return true;
        wireless_radio_set(WIRELESS_BT, false);
        return false;
    }
    if (!s_events) return true;
    s_shutting_down = true;
    event_t request = {.type = POWER_OFF};
    if (xQueueSendToFront(s_events, &request, pdMS_TO_TICKS(100)) == pdTRUE) return true;
    s_shutting_down = false;
    wireless_radio_set(WIRELESS_BT, true);
    return false;
}

static void remember_target(void)
{
    bt_music_device_t saved[BT_SAVED_DEVICES] = {s_target};
    unsigned count = 1;
    for (unsigned index = 0; index < s_view.saved_count && count < BT_SAVED_DEVICES; index++) {
        const bt_music_device_t *old = &s_view.saved[index];
        if (memcmp(old->address, s_target.address, 6)) saved[count++] = *old;
        else if (!saved[0].name[0]) saved[0] = *old;
    }
    size_t size = count * sizeof(saved[0]);
    if (!s_view.save_error && count == s_view.saved_count && !memcmp(saved, s_view.saved, size)) return;
    nvs_handle_t handle;
    esp_err_t result = nvs_open("ui", NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_blob(handle, "bt_peers_v1", saved, size);
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    portENTER_CRITICAL(&s_lock);
    s_view.save_error = result != ESP_OK;
    s_view.saved_count = count;
    memcpy(s_view.saved, saved, size);
    s_view.revision++;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "saved peers=%u result=%s", count, esp_err_to_name(result));
}

static void toggle_auto(void)
{
    bool enabled = !s_view.auto_connect;
    nvs_handle_t handle;
    esp_err_t result = nvs_open("ui", NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_u8(handle, "bt_auto", enabled);
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    portENTER_CRITICAL(&s_lock);
    if (result == ESP_OK) s_view.auto_connect = enabled;
    else s_view.save_error = true;
    s_view.revision++;
    portEXIT_CRITICAL(&s_lock);
    if (result != ESP_OK) return;
    if (!enabled && s_automatic && (s_view.state == BT_STARTING || s_view.state == BT_RETRYING ||
                                    s_view.state == BT_CONNECTING)) post((event_t){.type = STOP});
    if (enabled && s_view.saved_count) post((event_t){.type = AUTO_CONNECT});
}

bool bt_music_prefers_aac(void)
{
    if (atomic_load(&s_preference) < 0) {
        uint8_t value = 0;
        nvs_handle_t handle;
        if (nvs_open("ui", NVS_READONLY, &handle) == ESP_OK) {
            nvs_get_u8(handle, "bt_aac", &value);
            nvs_close(handle);
        }
        atomic_store(&s_preference, value != 0);
    }
    return atomic_load(&s_preference) == 1;
}

bool bt_music_prefer(bool aac)
{
    if (bt_music_prefers_aac() == aac) return true;
    nvs_handle_t handle;
    if (nvs_open("ui", NVS_READWRITE, &handle) != ESP_OK) return false;
    esp_err_t err = nvs_set_u8(handle, "bt_aac", aac);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) return false;
    atomic_store(&s_preference, aac);
    return !s_events || post((event_t){.type = SWITCH_CODEC});
}

static void discovery(esp_bt_gap_cb_param_t *param)
{
    uint32_t cod = 0;
    char name[80] = {0};
    for (int index = 0; index < param->disc_res.num_prop; index++) {
        esp_bt_gap_dev_prop_t *prop = &param->disc_res.prop[index];
        if (!prop->val || prop->len <= 0) continue;
        if (prop->type == ESP_BT_GAP_DEV_PROP_COD && prop->len >= sizeof(cod)) {
            memcpy(&cod, prop->val, sizeof(cod));
        } else if (prop->type == ESP_BT_GAP_DEV_PROP_BDNAME) {
            snprintf(name, sizeof(name), "%.*s", prop->len, (char *)prop->val);
        } else if (prop->type == ESP_BT_GAP_DEV_PROP_EIR && !name[0]) {
            uint8_t length = 0;
            uint8_t *text = esp_bt_gap_resolve_eir_data(prop->val, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &length);
            if (!text) text = esp_bt_gap_resolve_eir_data(prop->val, ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME, &length);
            if (text) snprintf(name, sizeof(name), "%.*s", length, (char *)text);
        }
    }
    bool audio = esp_bt_gap_get_cod_major_dev(cod) == ESP_BT_COD_MAJOR_DEV_AV ||
                 (esp_bt_gap_get_cod_srvc(cod) & ESP_BT_COD_SRVC_RENDERING);
    uint8_t *address = param->disc_res.bda;
    portENTER_CRITICAL(&s_lock);
    unsigned index = 0;
    while (index < s_view.count && memcmp(s_view.devices[index].address, address, 6)) index++;
    if (s_view.state == BT_SCANNING && index < BT_MUSIC_DEVICES && (audio || index < s_view.count)) {
        bt_music_device_t *device = &s_view.devices[index];
        if (index == s_view.count) {
            s_view.count++;
            memcpy(device->address, address, 6);
            device->name[0] = 0;
        }
        if (name[0]) strlcpy(device->name, name, sizeof(device->name));
        s_view.revision++;
    }
    portEXIT_CRITICAL(&s_lock);
}

static void gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param)
{
    if (event == ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT)
        ESP_LOGW(TAG, "ACL down reason=0x%x", (unsigned)param->acl_disconn_cmpl_stat.reason);
    if (event == ESP_BT_GAP_DISC_RES_EVT) discovery(param);
    if (event == ESP_BT_GAP_DISC_STATE_CHANGED_EVT && param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED)
        post((event_t){.type = SCAN_DONE});
}

static void audio_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param)
{
    switch (event) {
    case ESP_A2D_PROF_STATE_EVT:
        if (param->a2d_prof_stat.init_state == ESP_A2D_DEINIT_SUCCESS) s_profile_down = true;
        if (param->a2d_prof_stat.init_state == ESP_A2D_INIT_SUCCESS) post((event_t){.type = PROFILE_READY});
        break;
    case ESP_A2D_SEP_REG_STATE_EVT:
        post((event_t){.type = SEP_READY, .success = param->a2d_sep_reg_stat.reg_state == ESP_A2D_SEP_REG_SUCCESS});
        break;
    case ESP_A2D_CONNECTION_STATE_EVT:
        if (param->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED)
            post((event_t){.type = LINK_UP, .link = {param->conn_stat.conn_hdl, param->conn_stat.audio_mtu}});
        if (param->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
            ESP_LOGW(TAG, "A2DP down reason=%d", param->conn_stat.disc_rsn);
            post((event_t){.type = LINK_DOWN});
        }
        break;
    case ESP_A2D_AUDIO_CFG_EVT:
        post((event_t){.type = CONFIGURED, .codec = param->audio_cfg.mcc});
        break;
    case ESP_A2D_AUDIO_STATE_EVT:
        post((event_t){.type = param->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED ? STARTED : SUSPENDED});
        break;
    case ESP_A2D_MEDIA_CTRL_ACK_EVT:
        if (param->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
            if (param->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY) post((event_t){.type = READY});
            if (param->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_START) post((event_t){.type = STARTED});
            if (param->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_SUSPEND) post((event_t){.type = SUSPENDED});
        }
        break;
    default: break;
    }
}

static void remote_key_cb(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *p)
{
    if (event != ESP_AVRC_TG_PASSTHROUGH_CMD_EVT ||
        p->psth_cmd.key_state != ESP_AVRC_PT_CMD_STATE_PRESSED) return;
    switch (p->psth_cmd.key_code) {
    case ESP_AVRC_PT_CMD_FORWARD: music_player_remote_key(false, 1); break;
    case ESP_AVRC_PT_CMD_BACKWARD: music_player_remote_key(false, -1); break;
    case ESP_AVRC_PT_CMD_PLAY: music_player_remote_key(true, 0); break;
    case ESP_AVRC_PT_CMD_PAUSE: music_player_remote_key(false, 0); break;
    default: break;
    }
}

static esp_err_t initialize_remote_keys(void)
{
    esp_err_t ret = esp_avrc_tg_init();
    if (ret != ESP_OK) return ret;
    ret = esp_avrc_tg_register_callback(remote_key_cb);
    if (ret != ESP_OK) return ret;
    esp_avrc_psth_bit_mask_t commands = {0};
    const esp_avrc_pt_cmd_t keys[] = {ESP_AVRC_PT_CMD_FORWARD, ESP_AVRC_PT_CMD_BACKWARD,
                                      ESP_AVRC_PT_CMD_PLAY, ESP_AVRC_PT_CMD_PAUSE};
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i)
        esp_avrc_psth_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &commands, keys[i]);
    return esp_avrc_tg_set_psth_cmd_filter(ESP_AVRC_PSTH_FILTER_SUPPORTED_CMD, &commands);
}

static esp_err_t initialize(void)
{
    if (!wireless_radio_enabled(WIRELESS_BT)) return ESP_ERR_INVALID_STATE;
    esp_err_t result;
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
        esp_bt_controller_config_t config = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
        if ((result = esp_bt_controller_init(&config)) != ESP_OK) return result;
    }
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED &&
        (result = esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT)) != ESP_OK) return result;
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_UNINITIALIZED) {
        esp_bluedroid_config_t config = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
        if ((result = esp_bluedroid_init_with_cfg(&config)) != ESP_OK) return result;
    }
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_INITIALIZED &&
        (result = esp_bluedroid_enable()) != ESP_OK) return result;
    if ((result = esp_bt_gap_register_callback(gap_cb)) != ESP_OK) return result;
    if ((result = esp_a2d_register_callback(audio_cb)) != ESP_OK) return result;
    esp_bt_gap_set_device_name("ZeroPlayer");
    esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
    uint8_t capability = ESP_BT_IO_CAP_NONE;
    esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &capability, sizeof(capability));
    esp_bt_pin_code_t pin = {'0','0','0','0'};
    esp_bt_gap_set_pin(ESP_BT_PIN_TYPE_FIXED, 4, pin);
    result = initialize_remote_keys();
    if (result != ESP_OK) ESP_LOGW(TAG, "AVRCP target: %s", esp_err_to_name(result));
    return esp_a2d_source_init();
}

static void scan(void)
{
    portENTER_CRITICAL(&s_lock);
    s_view.count = 0;
    portEXIT_CRITICAL(&s_lock);
    state(BT_SCANNING);
    if (esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 8, 0) != ESP_OK) state(BT_FAILED);
}

static void connect_target(void)
{
    esp_a2d_mcc_t sbc = {.type = ESP_A2D_MCT_SBC};
    sbc.cie.sbc_info = (esp_a2d_cie_sbc_t){
        .samp_freq = ESP_A2D_SBC_CIE_SF_44K,
        .ch_mode = ESP_A2D_SBC_CIE_CH_MODE_MONO | ESP_A2D_SBC_CIE_CH_MODE_STEREO | ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO,
        .block_len = ESP_A2D_SBC_CIE_BLOCK_LEN_4 | ESP_A2D_SBC_CIE_BLOCK_LEN_8 |
                     ESP_A2D_SBC_CIE_BLOCK_LEN_12 | ESP_A2D_SBC_CIE_BLOCK_LEN_16,
        .num_subbands = ESP_A2D_SBC_CIE_NUM_SUBBANDS_8, .alloc_mthd = ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS,
        .min_bitpool = 2, .max_bitpool = 53,
    };
    esp_a2d_mcc_t aac = {.type = ESP_A2D_MCT_M24};
    aac.cie.m24_info = (esp_a2d_cie_m24_t){
        .obj_type = ESP_A2D_M24_CIE_OBJ_TYPE_2_AAC_LC,
        .samp_freq1 = ESP_A2D_M24_CIE_SF1_44K, .ch = ESP_A2D_M24_CIE_CH_2,
        .br1 = 1, .br2 = 0xf4, .br3 = 0,
    };
    s_codec.type = ESP_A2D_MCT_NON_A2DP;
    s_started = s_jack_clear = s_jack_suspending = false;
    s_next_jack_poll = 0;
    s_reconnect = s_failed = false;
    state(BT_CONNECTING);
    /* Bluedroid picks one local rate before matching the sink. Give the
       preferred codec separate SEPs so a 48-only sink can match too. */
    bool prefer_aac = bt_music_prefers_aac() && !s_fallback;
    esp_a2d_mcc_t primary = prefer_aac ? aac : sbc;
    esp_a2d_mcc_t second = primary;
    if (prefer_aac) {
        second.cie.m24_info.samp_freq1 = 0;
        second.cie.m24_info.samp_freq2 = ESP_A2D_M24_CIE_SF2_48K;
        sbc.cie.sbc_info.samp_freq |= ESP_A2D_SBC_CIE_SF_48K;
    } else {
        second.cie.sbc_info.samp_freq = ESP_A2D_SBC_CIE_SF_48K;
        aac.cie.m24_info.samp_freq2 = ESP_A2D_M24_CIE_SF2_48K;
    }
    ESP_LOGI(TAG, "preferred=%s fallback=%d", prefer_aac ? "AAC" : "SBC", s_fallback);
    s_pending = 3;
    /* Install SBC first, including when switching the preferred codec. */
    if (esp_a2d_source_register_stream_endpoint(prefer_aac ? 2 : 0, prefer_aac ? &sbc : &primary) != ESP_OK ||
        esp_a2d_source_register_stream_endpoint(1, &second) != ESP_OK ||
        esp_a2d_source_register_stream_endpoint(prefer_aac ? 0 : 2, prefer_aac ? &primary : &aac) != ESP_OK) {
        s_pending = 0;
        state(BT_FAILED);
    }
}

static void disconnect(bool failed)
{
    ESP_LOGW(TAG, "local disconnect state=%d failed=%d reconnect=%d", s_view.state, failed, s_reconnect);
    s_failed = failed;
    bt_encoder_stop();
    if (esp_a2d_source_disconnect(s_target.address) == ESP_OK) state(BT_STOPPING);
    else {
        s_reconnect = false;
        state(BT_FAILED);
    }
}

static void audio_failure(void)
{
    s_audio_error = true;
    s_reconnect = !s_fallback && (s_codec.type == ESP_A2D_MCT_M24 ||
                  (s_codec.type == ESP_A2D_MCT_NON_A2DP && bt_music_prefers_aac()));
    if (s_reconnect) s_fallback = true;
    ESP_LOGE(TAG, "audio failure codec=%d retry SBC=%d", s_codec.type, s_reconnect);
    disconnect(true);
}

static void recover_stream(bool stalled)
{
    int64_t now = esp_timer_get_time();
    if (now - s_last_recovery > 30000000) s_recoveries = 0;
    s_last_recovery = now;
    s_started = false;
    s_recovering = true;
    bt_encoder_suspend();
    s_audio_error = ++s_recoveries > 3;
    s_retry = now + 700000;
    state(BT_CONNECTED);
    ESP_LOGW(TAG, "stream recovery %u stalled=%d", s_recoveries, stalled);
    if (stalled && !s_audio_error) esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_SUSPEND);
}

static void suspend_for_jack(void)
{
    s_jack_suspending = true;
    esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_SUSPEND);
}

static void poll_headphone(void)
{
    int64_t now = esp_timer_get_time();
    if (now < s_next_jack_poll) return;
    bool first = s_next_jack_poll == 0;
    s_next_jack_poll = now + JACK_POLL_US;
    bool present = false;
    esp_err_t err = cs43131_headphone_present(&present);
    bool clear = err == ESP_OK && !present;
    bool changed = s_jack_clear != clear;
    s_jack_clear = clear;
    if (first || changed) {
        ESP_LOGI(TAG, "headphone jack: %s", err != ESP_OK ? esp_err_to_name(err) :
                 present ? "inserted" : "empty");
    }
    if (!clear) {
        if (s_view.state == BT_STREAMING || changed) {
            bt_encoder_stop();
            s_recovering = s_audio_error = false;
            s_recoveries = 0;
            state(BT_CONNECTED);
        }
    } else if (changed) {
        s_since = now;
        s_retry = now;
    }
    /* An insertion can overlap a START already pending in the stack. Keep
       trying SUSPEND until it completes, even if the plug is removed meanwhile. */
    if ((!clear && s_started) || s_jack_suspending) suspend_for_jack();
}

static void start_stream(void)
{
    if (!s_jack_clear || s_jack_suspending || !s_started || s_codec.type == ESP_A2D_MCT_NON_A2DP) return;
    if (s_view.state != BT_CONNECTED && s_view.state != BT_STREAMING) return;
    if ((s_fallback && s_codec.type != ESP_A2D_MCT_SBC) || !bt_encoder_start(&s_codec, s_handle, s_mtu)) {
        audio_failure();
        return;
    }
    s_audio_error = false;
    s_recovering = false;
    s_automatic = false;
    state(BT_STREAMING);
}

static void retry_later(void)
{
    if (s_attempts >= 3 || !s_view.auto_connect) {
        s_automatic = false;
        state(BT_IDLE);
        return;
    }
    s_automatic = true;
    s_next_connect = esp_timer_get_time() + (2000000LL << s_attempts);
    state(BT_RETRYING);
}

static void handle_event(event_t *event)
{
    bt_music_state_t current = s_view.state;
    switch (event->type) {
    case POWER_OFF:
        break;
    case TOGGLE_AUTO:
        toggle_auto();
        break;
    case POWER_ON:
    case AUTO_CONNECT:
    case CONNECT:
    case SCAN:
        if (current != BT_IDLE && current != BT_FAILED && current != BT_RETRYING &&
            !(event->type == CONNECT && current == BT_SCANNING)) break;
        if (event->type == AUTO_CONNECT && (!s_view.auto_connect || !s_view.saved_count)) break;
        if (event->type == POWER_ON && s_initialized) break;
        s_cancelled = event->type == POWER_ON;
        s_direct = event->type == AUTO_CONNECT || event->type == CONNECT;
        s_automatic = event->type == AUTO_CONNECT;
        s_attempts = s_automatic ? 1 : 0;
        if (s_direct) s_target = s_automatic ? s_view.saved[0] : event->device;
        s_audio_error = s_fallback = false;
        if (current == BT_SCANNING && esp_bt_gap_cancel_discovery() == ESP_OK) {
            s_reconnect = true;
            state(BT_CONNECTING);
        } else if (s_initialized) {
            if (s_direct) connect_target();
            else scan();
        } else {
            state(BT_STARTING);
            esp_err_t result = initialize();
            if (result != ESP_OK) {
                ESP_LOGE(TAG, "init: %s", esp_err_to_name(result));
                state(BT_FAILED);
            }
        }
        break;
    case PROFILE_READY:
        s_initialized = true;
        ESP_LOGI(TAG, "A2DP ready");
        if (current != BT_STARTING) break;
        if (s_cancelled) state(BT_IDLE);
        else if (s_direct) connect_target();
        else scan();
        break;
    case SCAN_DONE:
        if (current == BT_SCANNING) state(BT_IDLE);
        else if (current == BT_CONNECTING && !s_pending && s_reconnect) connect_target();
        break;
    case SEP_READY:
        if (current != BT_CONNECTING || !s_pending) break;
        if (!event->success) s_failed = true;
        if (--s_pending == 0 && (s_failed || esp_a2d_source_connect(s_target.address) != ESP_OK)) {
            if (s_automatic) retry_later();
            else state(BT_FAILED);
        }
        break;
    case CONFIGURED:
        ESP_LOGI(TAG, "configured codec=%d state=%d", event->codec.type, current);
        if (current == BT_STREAMING && !memcmp(&s_codec, &event->codec, sizeof(s_codec))) break;
        s_codec = event->codec;
        start_stream();
        break;
    case LINK_UP:
        if ((current == BT_CONNECTED || current == BT_STREAMING) && s_handle == event->link.handle) break;
        s_recoveries = 0;
        s_recovering = false;
        s_audio_error = false;
        s_handle = event->link.handle;
        s_mtu = event->link.mtu;
        s_retry = esp_timer_get_time() + 350000;
        if (current != BT_CONNECTING) disconnect(false);
        else {
            remember_target();
            s_automatic = false;
            state(BT_CONNECTED);
            poll_headphone();
            start_stream();
        }
        break;
    case READY:
        if (current == BT_CONNECTED && s_jack_clear && !s_jack_suspending && !s_started &&
            !(s_recovering && s_audio_error))
            esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_START);
        break;
    case STARTED:
        if (current != BT_CONNECTED && current != BT_CONNECTING && current != BT_STREAMING) break;
        if (s_started) break;
        s_started = true;
        if (current == BT_CONNECTED && !s_jack_clear) suspend_for_jack();
        else start_stream();
        break;
    case SUSPENDED:
        if (s_jack_suspending) {
            s_jack_suspending = false;
            s_since = s_retry = esp_timer_get_time();
        }
        s_started = false;
        if (current == BT_STREAMING) recover_stream(false);
        break;
    case SWITCH_CODEC:
        s_fallback = false;
        if (current == BT_CONNECTED || current == BT_STREAMING) {
            s_reconnect = true;
            disconnect(false);
        }
        break;
    case STOP: {
        bool waiting = s_reconnect;
        s_reconnect = false;
        s_cancelled = true;
        s_automatic = false;
        if (current == BT_RETRYING) state(BT_IDLE);
        else if (current == BT_SCANNING) esp_bt_gap_cancel_discovery();
        else if (current == BT_CONNECTING && (s_pending || waiting)) {
            s_pending = 0;
            state(BT_IDLE);
        } else if (current == BT_CONNECTED || current == BT_STREAMING || current == BT_CONNECTING) disconnect(false);
        break;
    }
    case LINK_DOWN:
        if (current != BT_STOPPING && current != BT_CONNECTED && current != BT_STREAMING &&
            current != BT_CONNECTING) break;
        bt_encoder_stop();
        s_handle = 0;
        if (s_reconnect && current == BT_STOPPING) connect_target();
        else if (!s_cancelled && s_view.auto_connect && (current == BT_STREAMING || current == BT_CONNECTED)) {
            if (esp_timer_get_time() - s_since > 30000000) s_attempts = 0;
            retry_later();
        } else if (current == BT_CONNECTING && s_automatic && !s_cancelled) retry_later();
        else state(s_failed || current == BT_CONNECTING ? BT_FAILED : BT_IDLE);
        break;
    }
}

static esp_err_t shutdown_stack(void)
{
    bt_encoder_stop();
    s_reconnect = s_automatic = s_recovering = s_started = false;
    s_cancelled = true;
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED) {
        if (s_view.state == BT_SCANNING) esp_bt_gap_cancel_discovery();
        if (s_view.state == BT_CONNECTED || s_view.state == BT_STREAMING ||
            s_view.state == BT_CONNECTING || s_view.state == BT_STOPPING) {
            if (s_view.state == BT_STOPPING || esp_a2d_source_disconnect(s_target.address) == ESP_OK) {
                event_t event;
                int64_t deadline = esp_timer_get_time() + 2000000;
                while (esp_timer_get_time() < deadline) {
                    if (xQueueReceive(s_events, &event, pdMS_TO_TICKS(50)) && event.type == LINK_DOWN) break;
                }
            }
        }
        s_profile_down = false;
        if (esp_a2d_source_deinit() == ESP_OK) {
            int64_t deadline = esp_timer_get_time() + 2000000;
            while (!s_profile_down && esp_timer_get_time() < deadline) vTaskDelay(pdMS_TO_TICKS(10));
        }
        esp_avrc_tg_deinit();
        esp_err_t err = esp_bluedroid_disable();
        if (err != ESP_OK) return err;
    }
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_INITIALIZED) {
        esp_err_t err = esp_bluedroid_deinit();
        if (err != ESP_OK) return err;
    }
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
        esp_err_t err = esp_bt_controller_disable();
        if (err != ESP_OK) return err;
    }
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) return esp_bt_controller_deinit();
    return ESP_OK;
}

static void worker(void *arg)
{
    (void)arg;
    event_t event;
    for (;;) {
        if (wireless_radio_enabled(WIRELESS_BT) &&
            (s_view.state == BT_CONNECTED || s_view.state == BT_STREAMING)) {
            poll_headphone();
        }
        TickType_t delay = s_view.state == BT_STREAMING ? 0 : pdMS_TO_TICKS(100);
        if (s_view.state == BT_IDLE || s_view.state == BT_FAILED) delay = portMAX_DELAY;
        if (xQueueReceive(s_events, &event, delay)) {
            if (event.type == POWER_OFF) {
                esp_err_t err = shutdown_stack();
                s_initialized = s_failed = s_audio_error = s_fallback = false;
                s_pending = s_handle = s_mtu = s_attempts = s_recoveries = 0;
                s_target = (bt_music_device_t){0};
                s_codec = (esp_a2d_mcc_t){0};
                portENTER_CRITICAL(&s_lock);
                s_view.count = 0;
                portEXIT_CRITICAL(&s_lock);
                ESP_LOGI(TAG, "Bluetooth shutdown: %s", esp_err_to_name(err));
                state(err == ESP_OK ? BT_IDLE : BT_FAILED);
                if (err == ESP_OK) {
                    vQueueDelete(s_events);
                    s_events = NULL;
                    s_shutting_down = false;
                    vTaskDelete(NULL);
                    return;
                }
                s_shutting_down = false;
                continue;
            }
            if (!wireless_radio_enabled(WIRELESS_BT)) continue;
            handle_event(&event);
            continue;
        }
        if (!wireless_radio_enabled(WIRELESS_BT)) continue;
        int64_t now = esp_timer_get_time();
        if (s_view.state == BT_RETRYING && now >= s_next_connect) {
            s_attempts++;
            connect_target();
        } else if (s_view.state == BT_SCANNING && now - s_since > 30000000) {
            esp_bt_gap_cancel_discovery();
            state(BT_IDLE);
        } else if (s_view.state == BT_STREAMING && !bt_encoder_pump()) {
            if (bt_encoder_stalled() || (s_codec.type == ESP_A2D_MCT_M24 && !s_recoveries)) recover_stream(true);
            else audio_failure();
        } else if (s_view.state == BT_CONNECTED && s_jack_clear &&
                   !s_jack_suspending && now >= s_retry) {
            s_retry = now + 700000;
            if (s_recovering && s_audio_error) continue;
            if (now - s_since > 10000000) {
                if (!s_recovering) audio_failure();
                else {
                    s_audio_error = true;
                    state(BT_CONNECTED);
                }
            } else if (!s_started) esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
        } else if (s_view.state == BT_CONNECTING && now - s_since > 20000000) {
            s_reconnect = false;
            disconnect(true);
        } else if ((s_view.state == BT_STOPPING || s_view.state == BT_STARTING) && now - s_since > 8000000) {
            bt_encoder_stop();
            state(BT_FAILED);
        }
    }
}

static bool ensure_worker(void)
{
    if (!wireless_radio_enabled(WIRELESS_BT) || s_shutting_down) return false;
    if (!s_events) {
        s_events = xQueueCreate(16, sizeof(event_t));
        if (!s_events) return false;
        if (xTaskCreatePinnedToCore(worker, "bt_music", 7168, NULL, 9, NULL, 0) != pdPASS) {
            vQueueDelete(s_events);
            s_events = NULL;
            return false;
        }
    }
    return true;
}

bool bt_music_scan(void)
{
    return ensure_worker() && post((event_t){.type = SCAN});
}

bool bt_music_toggle_auto(void)
{
    return ensure_worker() && post((event_t){.type = TOGGLE_AUTO});
}

bool bt_music_connect(const bt_music_device_t *device)
{
    return ensure_worker() && post((event_t){.type = CONNECT, .device = *device});
}

bool bt_music_stop(void)
{
    return post((event_t){.type = STOP});
}
