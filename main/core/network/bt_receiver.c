#include "bt_receiver.h"
#include "core/hardware/audio/audio_out.h"
#include "driver/i2s_std.h"
#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "esp_sbc_dec.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define TAG "bt_receiver"
#define BT_NAME "FakePod S31 BT"
#define ART_MAX (96 * 1024)

static QueueHandle_t packets, configs, art_jobs;
static SemaphoreHandle_t view_lock;
static bt_receiver_view_t view;
static uint8_t *ready_pixels;
static uint32_t ready_track;
static atomic_bool streaming, ct_connected, remote_playing;
static atomic_uint audio_epoch, transaction;
static bool ct_art, ca_connected, ca_pending;
static uint32_t ca_track;
static uint8_t ca_handle[8], wanted_handle[8], last_handle[8], *jpeg;
static size_t jpeg_size;
static uint32_t wanted_track;
static esp_avrc_rn_evt_cap_mask_t notifications;

typedef struct { esp_a2d_audio_buff_t *buf; unsigned epoch; } packet_t;
typedef struct { uint8_t *data; size_t length; uint32_t track; } art_job_t;

static uint8_t tl(void) { return atomic_fetch_add(&transaction, 1) & 15; }

void bt_receiver_view(bt_receiver_view_t *out)
{
    if (!view_lock) { *out = (bt_receiver_view_t){0}; return; }
    xSemaphoreTake(view_lock, portMAX_DELAY);
    *out = view;
    xSemaphoreGive(view_lock);
}

uint8_t *bt_receiver_take_art(uint32_t *track)
{
    if (!view_lock) return NULL;
    xSemaphoreTake(view_lock, portMAX_DELAY);
    uint8_t *pixels = ready_pixels;
    if (pixels) *track = ready_track;
    ready_pixels = NULL;
    xSemaphoreGive(view_lock);
    return pixels;
}

static void clear_track(void)
{
    xSemaphoreTake(view_lock, portMAX_DELAY);
    ++view.track;
    view.title[0] = view.artist[0] = 0;
    xSemaphoreGive(view_lock);
    wanted_handle[0] = last_handle[0] = 0;
}

static uint8_t *decode_art(const art_job_t *job)
{
    jpeg_dec_handle_t dec = NULL;
    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_io_t io = {.inbuf = job->data, .inbuf_len = job->length};
    jpeg_dec_header_info_t info = {0};
    int bytes = 0;
    uint8_t *rgb = NULL, *out = NULL;
    if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK) return NULL;
    if (jpeg_dec_parse_header(dec, &io, &info) != JPEG_ERR_OK ||
        !info.width || !info.height || info.width > 512 || info.height > 512 ||
        jpeg_dec_get_outbuf_len(dec, &bytes) != JPEG_ERR_OK || bytes <= 0) goto done;
    rgb = heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!rgb) goto done;
    io.outbuf = rgb;
    io.out_size = bytes;
    if (jpeg_dec_process(dec, &io) != JPEG_ERR_OK) goto done;
    int side = BT_RECORD_ART_SIZE;
    out = heap_caps_malloc(side * side * 3, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) goto done;
    int crop = info.width < info.height ? info.width : info.height;
    for (int y = 0; y < side; ++y) for (int x = 0; x < side; ++x) {
        int sx = (info.width - crop) / 2 + x * crop / side;
        int sy = (info.height - crop) / 2 + y * crop / side;
        int i = 2 * (sy * info.width + sx), j = 3 * (y * side + x);
        int dx = 2*x + 1 - side, dy = 2*y + 1 - side;
        out[j] = rgb[i];
        out[j+1] = rgb[i+1];
        out[j+2] = dx*dx + dy*dy <= side*side ? 255 : 0;
    }
done:
    free(rgb);
    jpeg_dec_close(dec);
    return out;
}

static void art_worker(void *arg)
{
    art_job_t job;
    while (xQueueReceive(art_jobs, &job, portMAX_DELAY) == pdTRUE) {
        uint8_t *pixels = decode_art(&job);
        free(job.data);
        if (!pixels) continue;
        xSemaphoreTake(view_lock, portMAX_DELAY);
        if (job.track == view.track) {
            free(ready_pixels);
            ready_pixels = pixels;
            ready_track = job.track;
            pixels = NULL;
        }
        xSemaphoreGive(view_lock);
        free(pixels);
    }
    vTaskDelete(NULL);
}

static void request_art(void)
{
    if (!ca_connected || ca_pending || !wanted_handle[0] ||
        !memcmp(wanted_handle, last_handle, 7)) return;
    jpeg = heap_caps_malloc(ART_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!jpeg) return;
    memcpy(ca_handle, wanted_handle, sizeof(ca_handle));
    ca_track = wanted_track;
    jpeg_size = 0;
    ca_pending = esp_avrc_ct_cover_art_get_linked_thumbnail(ca_handle) == ESP_OK;
    if (!ca_pending) { free(jpeg); jpeg = NULL; }
}

static void request_metadata(void)
{
    esp_avrc_ct_send_metadata_cmd(tl(), ESP_AVRC_MD_ATTR_TITLE | ESP_AVRC_MD_ATTR_ARTIST |
                                      (ct_art ? ESP_AVRC_MD_ATTR_COVER_ART : 0));
}

static void set_playing(bool playing)
{
    atomic_store(&remote_playing, playing);
    xSemaphoreTake(view_lock, portMAX_DELAY);
    view.playing = playing;
    xSemaphoreGive(view_lock);
}

static void register_notification(esp_avrc_rn_event_ids_t event)
{
    if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &notifications, event))
        esp_avrc_ct_send_register_notification_cmd(tl(), event, 0);
}

static void avrc_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *p)
{
    switch (event) {
    case ESP_AVRC_CT_CONNECTION_STATE_EVT:
        atomic_store(&ct_connected, p->conn_stat.connected);
        xSemaphoreTake(view_lock, portMAX_DELAY);
        view.controls = p->conn_stat.connected;
        xSemaphoreGive(view_lock);
        if (p->conn_stat.connected) {
            esp_avrc_ct_send_get_rn_capabilities_cmd(tl());
            esp_avrc_ct_send_get_play_status_cmd(tl());
            request_metadata();
        } else {
            notifications = (esp_avrc_rn_evt_cap_mask_t){0};
            ct_art = ca_connected = ca_pending = false;
            free(jpeg);
            jpeg = NULL;
            clear_track();
        }
        break;
    case ESP_AVRC_CT_REMOTE_FEATURES_EVT:
        ct_art = !!(p->rmt_feats.tg_feat_flag & ESP_AVRC_FEAT_FLAG_TG_COVER_ART);
        if (ct_art && !ca_connected) esp_avrc_ct_cover_art_connect(ESP_AVRC_CA_MTU_MAX);
        break;
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT:
        notifications = p->get_rn_caps_rsp.evt_set;
        register_notification(ESP_AVRC_RN_TRACK_CHANGE);
        register_notification(ESP_AVRC_RN_PLAY_STATUS_CHANGE);
        break;
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT:
        if (p->change_ntf.event_id == ESP_AVRC_RN_TRACK_CHANGE) {
            clear_track();
            request_metadata();
            register_notification(ESP_AVRC_RN_TRACK_CHANGE);
        } else if (p->change_ntf.event_id == ESP_AVRC_RN_PLAY_STATUS_CHANGE) {
            set_playing(p->change_ntf.event_parameter.playback == ESP_AVRC_PLAYBACK_PLAYING);
            register_notification(ESP_AVRC_RN_PLAY_STATUS_CHANGE);
        }
        break;
    case ESP_AVRC_CT_PLAY_STATUS_RSP_EVT:
        set_playing(p->play_status_rsp.play_status == ESP_AVRC_PLAYBACK_PLAYING);
        break;
    case ESP_AVRC_CT_METADATA_RSP_EVT: {
        if (!p->meta_rsp.attr_text || p->meta_rsp.attr_length <= 0) break;
        unsigned len = p->meta_rsp.attr_length;
        if (p->meta_rsp.attr_id == ESP_AVRC_MD_ATTR_COVER_ART && len == 7) {
            memcpy(wanted_handle, p->meta_rsp.attr_text, 7);
            wanted_handle[7] = 0;
            xSemaphoreTake(view_lock, portMAX_DELAY);
            wanted_track = view.track;
            xSemaphoreGive(view_lock);
            request_art();
        } else {
            xSemaphoreTake(view_lock, portMAX_DELAY);
            char *dst = NULL;
            if (p->meta_rsp.attr_id == ESP_AVRC_MD_ATTR_TITLE) { dst = view.title; if (len >= sizeof(view.title)) len = sizeof(view.title)-1; }
            if (p->meta_rsp.attr_id == ESP_AVRC_MD_ATTR_ARTIST) { dst = view.artist; if (len >= sizeof(view.artist)) len = sizeof(view.artist)-1; }
            if (dst) {
                while (len && len < p->meta_rsp.attr_length &&
                       (p->meta_rsp.attr_text[len] & 0xc0) == 0x80) --len;
                memcpy(dst, p->meta_rsp.attr_text, len);
                dst[len] = 0;
            }
            xSemaphoreGive(view_lock);
        }
        break;
    }
    case ESP_AVRC_CT_COVER_ART_STATE_EVT:
        ca_connected = p->cover_art_state.state == ESP_AVRC_COVER_ART_CONNECTED;
        if (ca_connected) {
            request_metadata();
            request_art();
        } else {
            ca_pending = false;
            free(jpeg);
            jpeg = NULL;
        }
        break;
    case ESP_AVRC_CT_COVER_ART_DATA_EVT:
        if (!ca_pending) break;
        if (p->cover_art_data.status != ESP_BT_STATUS_SUCCESS) {
            free(jpeg);
            jpeg = NULL;
        } else if (jpeg && p->cover_art_data.data_len) {
            unsigned n = p->cover_art_data.data_len;
            if (n <= ART_MAX - jpeg_size && p->cover_art_data.p_data) {
                memcpy(jpeg + jpeg_size, p->cover_art_data.p_data, n);
                jpeg_size += n;
            } else { free(jpeg); jpeg = NULL; }
        }
        if (p->cover_art_data.final || p->cover_art_data.status != ESP_BT_STATUS_SUCCESS) {
            ca_pending = false;
            if (wanted_track == ca_track && !memcmp(ca_handle, wanted_handle, 7)) {
                memcpy(last_handle, ca_handle, 7);
                art_job_t job = {.data = jpeg, .length = jpeg_size, .track = ca_track};
                if (jpeg && jpeg_size && xQueueSend(art_jobs, &job, 0) == pdTRUE) jpeg = NULL;
            }
            free(jpeg);
            jpeg = NULL;
            request_art();
        }
        break;
    default: break;
    }
}

void bt_receiver_key(bt_receiver_key_t key)
{
    if (!atomic_load(&ct_connected)) return;
    uint8_t cmd = key == BT_RX_PREV ? ESP_AVRC_PT_CMD_BACKWARD :
                  key == BT_RX_NEXT ? ESP_AVRC_PT_CMD_FORWARD :
                  atomic_load(&remote_playing) ? ESP_AVRC_PT_CMD_PAUSE : ESP_AVRC_PT_CMD_PLAY;
    if (esp_avrc_ct_send_passthrough_cmd(tl(), cmd, ESP_AVRC_PT_CMD_STATE_PRESSED) == ESP_OK)
        esp_avrc_ct_send_passthrough_cmd(tl(), cmd, ESP_AVRC_PT_CMD_STATE_RELEASED);
}

static bool set_rate(unsigned rate)
{
    i2s_chan_handle_t tx = audio_out_get_i2s();
    i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(rate);
    clk.clk_src = I2S_CLK_SRC_APLL;
    clk.mclk_multiple = I2S_MCLK_MULTIPLE_128;
    if (i2s_channel_disable(tx) != ESP_OK) return false;
    esp_err_t ret = i2s_channel_reconfig_std_clock(tx, &clk);
    esp_err_t enabled = i2s_channel_enable(tx);
    return ret == ESP_OK && enabled == ESP_OK && audio_out_set_sample_rate(rate) == ESP_OK;
}

static void pcm_worker(void *arg)
{
    static int16_t pcm[2048];
    static int32_t slots[4096];
    void *decoder = NULL;
    esp_a2d_mcc_t codec;
    packet_t packet;
    unsigned channels = 2;
    for (;;) {
        if (xQueueReceive(configs, &codec, 0) == pdTRUE) {
            if (decoder) esp_sbc_dec_close(decoder);
            decoder = NULL;
            if (codec.type == ESP_A2D_MCT_SBC) {
                const esp_a2d_cie_sbc_t *sbc = &codec.cie.sbc_info;
                unsigned hz = sbc->samp_freq & ESP_A2D_SBC_CIE_SF_48K ? 48000 :
                              sbc->samp_freq & ESP_A2D_SBC_CIE_SF_44K ? 44100 : 32000;
                channels = sbc->ch_mode & ESP_A2D_SBC_CIE_CH_MODE_MONO ? 1 : 2;
                esp_sbc_dec_cfg_t cfg = ESP_SBC_DEC_CONFIG_DEFAULT();
                cfg.ch_num = channels;
                if (set_rate(hz) && esp_sbc_dec_open(&cfg, sizeof(cfg), &decoder) == ESP_AUDIO_ERR_OK)
                    ESP_LOGI(TAG, "SBC %u Hz, %u channels", hz, channels);
                else ESP_LOGE(TAG, "SBC output setup failed");
            }
        }
        if (xQueueReceive(packets, &packet, pdMS_TO_TICKS(10)) != pdTRUE) continue;
        if (uxQueueMessagesWaiting(configs) == 0 && decoder &&
            packet.epoch == atomic_load(&audio_epoch) && atomic_load(&streaming)) {
            esp_audio_dec_in_raw_t raw = {.buffer = packet.buf->data, .len = packet.buf->data_len};
            while (raw.len && packet.epoch == atomic_load(&audio_epoch) && atomic_load(&streaming)) {
                esp_audio_dec_out_frame_t out = {.buffer = (uint8_t *)pcm, .len = sizeof(pcm)};
                esp_audio_dec_info_t info = {0};
                if (esp_sbc_dec_decode(decoder, &raw, &out, &info) != ESP_AUDIO_ERR_OK ||
                    !raw.consumed || raw.consumed > raw.len || out.decoded_size > sizeof(pcm)) break;
                unsigned frames = out.decoded_size / (sizeof(*pcm) * channels);
                for (unsigned i = 0; i < frames; ++i) {
                    slots[i*2] = (int32_t)pcm[i*channels] * 65536;
                    slots[i*2+1] = (int32_t)pcm[i*channels + channels-1] * 65536;
                }
                size_t written;
                if (frames) i2s_channel_write(audio_out_get_i2s(), slots, frames * 8, &written, 35);
                raw.buffer += raw.consumed;
                raw.len -= raw.consumed;
            }
        }
        esp_a2d_audio_buff_free(packet.buf);
    }
}

static void rx_data(esp_a2d_conn_hdl_t handle, esp_a2d_audio_buff_t *buf)
{
    packet_t pkt = {buf, atomic_load(&audio_epoch)};
    if (!atomic_load(&streaming) || xQueueSend(packets, &pkt, 0) != pdTRUE)
        esp_a2d_audio_buff_free(buf);
}

static void fail(void)
{
    xSemaphoreTake(view_lock, portMAX_DELAY);
    view.failed = true;
    xSemaphoreGive(view_lock);
}

static void a2dp_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *p)
{
    switch (event) {
    case ESP_A2D_PROF_STATE_EVT: {
        if (p->a2d_prof_stat.init_state != ESP_A2D_INIT_SUCCESS) { fail(); break; }
        esp_a2d_mcc_t sbc = {.type = ESP_A2D_MCT_SBC, .cie.sbc_info = {
            .samp_freq = ESP_A2D_SBC_CIE_SF_44K | ESP_A2D_SBC_CIE_SF_48K,
            .ch_mode = ESP_A2D_SBC_CIE_CH_MODE_MONO | ESP_A2D_SBC_CIE_CH_MODE_DUAL_CHANNEL |
                       ESP_A2D_SBC_CIE_CH_MODE_STEREO | ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO,
            .block_len = ESP_A2D_SBC_CIE_BLOCK_LEN_4 | ESP_A2D_SBC_CIE_BLOCK_LEN_8 |
                         ESP_A2D_SBC_CIE_BLOCK_LEN_12 | ESP_A2D_SBC_CIE_BLOCK_LEN_16,
            .num_subbands = ESP_A2D_SBC_CIE_NUM_SUBBANDS_4 | ESP_A2D_SBC_CIE_NUM_SUBBANDS_8,
            .alloc_mthd = ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR | ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS,
            .min_bitpool = 2, .max_bitpool = 53,
        }};
        if (esp_a2d_sink_register_stream_endpoint(0, &sbc) != ESP_OK) fail();
        break;
    }
    case ESP_A2D_SEP_REG_STATE_EVT:
        if (p->a2d_sep_reg_stat.reg_state == ESP_A2D_SEP_REG_SUCCESS) {
            if (esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE) != ESP_OK) fail();
            else ESP_LOGI(TAG, "Discoverable as %s", BT_NAME);
        } else fail();
        break;
    case ESP_A2D_CONNECTION_STATE_EVT:
        if (p->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED ||
            p->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
            bool connected = p->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED;
            if (!connected) {
                atomic_store(&streaming, false);
                atomic_fetch_add(&audio_epoch, 1);
                set_playing(false);
            }
            xSemaphoreTake(view_lock, portMAX_DELAY);
            view.connected = connected;
            xSemaphoreGive(view_lock);
            esp_bt_gap_set_scan_mode(connected ? ESP_BT_NON_CONNECTABLE : ESP_BT_CONNECTABLE,
                                     connected ? ESP_BT_NON_DISCOVERABLE : ESP_BT_GENERAL_DISCOVERABLE);
        }
        break;
    case ESP_A2D_AUDIO_STATE_EVT: {
        bool playing = p->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED;
        if (!playing) atomic_fetch_add(&audio_epoch, 1);
        atomic_store(&streaming, playing);
        set_playing(playing);
        break;
    }
    case ESP_A2D_AUDIO_CFG_EVT:
        xQueueOverwrite(configs, &p->audio_cfg.mcc);
        atomic_fetch_add(&audio_epoch, 1);
        break;
    default: break;
    }
}

static void gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *p)
{
    if (event == ESP_BT_GAP_CFM_REQ_EVT) esp_bt_gap_ssp_confirm_reply(p->cfm_req.bda, true);
    else if (event == ESP_BT_GAP_PIN_REQ_EVT) {
        esp_bt_pin_code_t pin = {'0','0','0','0'};
        esp_bt_gap_pin_reply(p->pin_req.bda, !p->pin_req.min_16_digit, 4, pin);
    }
}

esp_err_t bt_receiver_start(void)
{
    if (!audio_out_dac_ready() || !audio_out_get_i2s()) return ESP_ERR_INVALID_STATE;
    packets = xQueueCreate(20, sizeof(packet_t));
    configs = xQueueCreate(1, sizeof(esp_a2d_mcc_t));
    art_jobs = xQueueCreate(2, sizeof(art_job_t));
    view_lock = xSemaphoreCreateMutex();
    if (!packets || !configs || !art_jobs || !view_lock) return ESP_ERR_NO_MEM;
    esp_bt_controller_config_t ctrl = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    esp_bluedroid_config_t host = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    uint8_t io_cap = ESP_BT_IO_CAP_NONE;
    esp_err_t ret;
#define START(call) do { if ((ret = (call)) != ESP_OK) { ESP_LOGE(TAG, "%s: %s", #call, esp_err_to_name(ret)); return ret; } } while (0)
    START(esp_bt_controller_init(&ctrl));
    START(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT));
    START(esp_bluedroid_init_with_cfg(&host));
    START(esp_bluedroid_enable());
    if (xTaskCreatePinnedToCore(pcm_worker, "bt_rx_pcm", 4608, NULL, 11, NULL, 1) != pdPASS ||
        xTaskCreatePinnedToCore(art_worker, "bt_rx_art", 4608, NULL, 3, NULL, 1) != pdPASS)
        return ESP_ERR_NO_MEM;
    START(esp_bt_gap_register_callback(gap_cb));
    START(esp_bt_gap_set_device_name(BT_NAME));
    START(esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &io_cap, sizeof(io_cap)));
    START(esp_avrc_ct_init());
    START(esp_avrc_ct_register_callback(avrc_cb));
    START(esp_a2d_register_callback(a2dp_cb));
    START(esp_a2d_sink_register_audio_data_callback(rx_data));
    START(esp_a2d_sink_init());
#undef START
    return ESP_OK;
}
