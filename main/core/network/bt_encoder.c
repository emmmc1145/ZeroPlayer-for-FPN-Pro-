#include "core/network/bt_encoder.h"
#include "core/network/bt_music.h"
#include "core/music/local_eq.h"
#include "core/music/spectrum.h"
#include "core/music/volume_control.h"
#include "esp_aac_enc.h"
#include "esp_sbc_enc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include <stdatomic.h>
#include <math.h>
#include <string.h>

// Bluedroid external codec only signals the consumer on successful enqueue.
// Wake it on congestion too, but never flood its shared event queue.
extern void bta_av_ci_src_data_ready(uint8_t channel);
#define BTA_AUDIO_CHANNEL 0x40
#define FIFO_BYTES (96 * 1024)
#define PREBUFFER_BYTES (24 * 1024)
#define EXTERNAL_RAM (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

typedef struct {
    void *codec;
    bool aac, mono;
    int input, output;
    uint8_t *pcm, *encoded;
    uint8_t *packet;
    uint16_t length, frames;
    uint16_t mtu;
    esp_a2d_conn_hdl_t handle;
    uint32_t timestamp, clock_remainder;
    uint32_t rate, source_rate, phase;
    int32_t last_left, last_right;
    unsigned packets, retries, underruns, wakes, sent_samples;
    int64_t last_wake, last_report;
    unsigned oversize, encode_us, encode_max, encoded_frames;
    int bitrate;
    int64_t due, report, waiting, blocked_since;
} encoder_t;

static encoder_t s_enc;
static StreamBufferHandle_t s_fifo;
static atomic_bool s_route;
static atomic_uint s_writers;
static atomic_bool s_muted;

static void enqueue_pcm(const int16_t *block, size_t bytes)
{
    const uint8_t *data = (const uint8_t *)block;
    while (bytes && atomic_load(&s_route)) {
        size_t sent = xStreamBufferSend(s_fifo, data, bytes, pdMS_TO_TICKS(25));
        data += sent;
        bytes -= sent;
    }
}

bool bt_music_local_pcm(int32_t *samples, size_t frames, uint32_t rate, uint8_t channels)
{
    spectrum_feed(samples, frames, rate, channels);
    local_eq_process(samples, frames, rate, channels);
    return bt_music_pcm(samples, frames, rate, channels);
}

bool bt_music_pcm(int32_t *samples, size_t frames, uint32_t rate, uint8_t channels)
{
    static int last_db = 1;
    static float gain;
    atomic_fetch_add(&s_writers, 1);
    if (!atomic_load(&s_route) || !rate || !channels || !frames) {
        atomic_fetch_sub(&s_writers, 1);
        if (atomic_load(&s_muted)) memset(samples, 0, frames * channels * sizeof(*samples));
        return false;
    }
    int level = volume_control_get();
    int db = level ? volume_control_level_to_db(level) : -150;
    if (db != last_db) {
        gain = level ? powf(10.0f, db / 20.0f) : 0;
        last_db = db;
    }
    /* s_route publishes the negotiated rate. close_encoder waits for this
       writer before resetting the rate and interpolation history together. */
    const uint32_t target = s_enc.rate;
    if (rate != s_enc.source_rate) {
        s_enc.source_rate = rate;
        s_enc.phase = 0;
        s_enc.last_left = samples[0] >> 16;
        s_enc.last_right = channels == 1 ? s_enc.last_left : samples[1] >> 16;
        ESP_LOGI("bt_music", "PCM %u -> %u Hz", (unsigned)rate, (unsigned)target);
    }
    const float step = 1.0f / target;
    int16_t block[256];
    size_t used = 0;
    for (size_t frame = 0; frame < frames && atomic_load(&s_route); frame++) {
        int32_t left = samples[frame * channels] >> 16;
        int32_t right = channels == 1 ? left : samples[frame * channels + 1] >> 16;
        if (rate == target) {
            block[used++] = left * gain;
            block[used++] = right * gain;
            if (used == 256) {
                enqueue_pcm(block, sizeof(block));
                used = 0;
            }
            continue;
        }
        while (s_enc.phase < target) {
            float fraction = s_enc.phase * step;
            block[used++] = (s_enc.last_left + (left - s_enc.last_left) * fraction) * gain;
            block[used++] = (s_enc.last_right + (right - s_enc.last_right) * fraction) * gain;
            s_enc.phase += rate;
            if (used == 256) {
                enqueue_pcm(block, sizeof(block));
                used = 0;
            }
        }
        s_enc.phase -= target;
        s_enc.last_left = left;
        s_enc.last_right = right;
    }
    if (used) enqueue_pcm(block, used * sizeof(int16_t));
    bool routed = atomic_load(&s_route);
    atomic_fetch_sub(&s_writers, 1);
    if (!routed) {
        if (atomic_load(&s_muted)) memset(samples, 0, frames * channels * sizeof(*samples));
    }
    return routed;
}

static void close_encoder(void)
{
    atomic_store(&s_route, false);
    while (atomic_load(&s_writers)) vTaskDelay(1);
    if (s_enc.codec) {
        if (s_enc.aac) esp_aac_enc_close(s_enc.codec);
        else esp_sbc_enc_close(s_enc.codec);
    }
    free(s_enc.pcm);
    free(s_enc.encoded);
    free(s_enc.packet);
    s_enc = (encoder_t){0};
}

void bt_encoder_stop(void)
{
    atomic_store(&s_muted, false);
    close_encoder();
    if (s_fifo) {
        vStreamBufferDeleteWithCaps(s_fifo);
        s_fifo = NULL;
    }
}

void bt_encoder_suspend(void)
{
    atomic_store(&s_muted, true);
    close_encoder();
}

/* AUDIO_CFG supplies a single selection, never a capability mask. */
static uint32_t negotiated_rate(const esp_a2d_mcc_t *codec)
{
    if (codec->type == ESP_A2D_MCT_SBC) {
        switch (codec->cie.sbc_info.samp_freq) {
        case ESP_A2D_SBC_CIE_SF_44K: return 44100;
        case ESP_A2D_SBC_CIE_SF_48K: return 48000;
        default: return 0;
        }
    }
    if (codec->type == ESP_A2D_MCT_M24) {
        const esp_a2d_cie_m24_t *aac = &codec->cie.m24_info;
        if (aac->samp_freq1 == ESP_A2D_M24_CIE_SF1_44K && !aac->samp_freq2) return 44100;
        if (!aac->samp_freq1 && aac->samp_freq2 == ESP_A2D_M24_CIE_SF2_48K) return 48000;
    }
    return 0;
}

bool bt_encoder_start(const esp_a2d_mcc_t *codec, esp_a2d_conn_hdl_t handle, uint16_t mtu)
{
    bt_encoder_suspend();
    s_enc.rate = negotiated_rate(codec);
    if (!s_enc.rate || !handle || mtu <= 32) goto fail;
    if (!s_fifo) s_fifo = xStreamBufferCreateWithCaps(FIFO_BYTES + 1, 1, EXTERNAL_RAM);
    if (!s_fifo) goto fail;
    uint8_t discard[256];
    while (xStreamBufferReceive(s_fifo, discard, sizeof(discard), 0)) {}
    s_enc.handle = handle;
    s_enc.mtu = mtu > 1556 ? 1536 : mtu - 20;
    if (codec->type == ESP_A2D_MCT_M24) {
        const esp_a2d_cie_m24_t *info = &codec->cie.m24_info;
        int bitrate = (info->br1 << 16) | (info->br2 << 8) | info->br3;
        ESP_LOGI("bt_music", "AAC object=%d rate=%d/%d ch=%d vbr=%d bitrate=%d mtu=%u",
                 info->obj_type, info->samp_freq1, info->samp_freq2, info->ch, info->vbr, bitrate, mtu);
        if ((info->obj_type != ESP_A2D_M24_CIE_OBJ_TYPE_2_AAC_LC &&
             info->obj_type != ESP_A2D_M24_CIE_OBJ_TYPE_4_AAC_LC) ||
            info->ch != ESP_A2D_M24_CIE_CH_2) goto fail;
        if (!bitrate || bitrate > 128000) bitrate = 128000;
        if (bitrate < 114000 || (bitrate * 1024 / (8 * s_enc.rate)) + 32 > s_enc.mtu) goto fail;
        esp_aac_enc_config_t config = {.sample_rate = s_enc.rate, .channel = 2,
            .bits_per_sample = 16, .bitrate = bitrate, .adts_used = false};
        s_enc.aac = true;
        s_enc.bitrate = bitrate;
        esp_audio_err_t result = esp_aac_enc_open(&config, sizeof(config), &s_enc.codec);
        if (result == ESP_AUDIO_ERR_OK)
            result = esp_aac_enc_get_frame_size(s_enc.codec, &s_enc.input, &s_enc.output);
        if (result != ESP_AUDIO_ERR_OK) {
            ESP_LOGE("bt_music", "AAC open/frame size error=%d", result);
            goto fail;
        }
    } else if (codec->type == ESP_A2D_MCT_SBC) {
        const esp_a2d_cie_sbc_t *info = &codec->cie.sbc_info;
        if (info->num_subbands != ESP_A2D_SBC_CIE_NUM_SUBBANDS_8) goto fail;
        esp_sbc_enc_config_t config = ESP_SBC_STD_ENC_CONFIG_DEFAULT();
        config.sample_rate = s_enc.rate;
        config.allocation_method = ESP_SBC_ALLOC_LOUDNESS;
        config.block_length = info->block_len == ESP_A2D_SBC_CIE_BLOCK_LEN_16 ? 16 :
                              info->block_len == ESP_A2D_SBC_CIE_BLOCK_LEN_12 ? 12 :
                              info->block_len == ESP_A2D_SBC_CIE_BLOCK_LEN_8 ? 8 : 4;
        s_enc.mono = info->ch_mode == ESP_A2D_SBC_CIE_CH_MODE_MONO;
        config.ch_mode = s_enc.mono ? ESP_SBC_CH_MODE_MONO :
                         info->ch_mode == ESP_A2D_SBC_CIE_CH_MODE_STEREO ? ESP_SBC_CH_MODE_STEREO : ESP_SBC_CH_MODE_JOINT_STEREO;
        config.bitpool = info->max_bitpool > 45 ? 45 : info->max_bitpool;
        if (config.bitpool < info->min_bitpool) config.bitpool = info->min_bitpool;
        if (config.bitpool > info->max_bitpool) goto fail;
        if (esp_sbc_enc_open(&config, sizeof(config), &s_enc.codec) != ESP_AUDIO_ERR_OK ||
            esp_sbc_enc_get_frame_size(s_enc.codec, &s_enc.input, &s_enc.output) != ESP_AUDIO_ERR_OK) goto fail;
    } else goto fail;
    if (s_enc.input <= 0 || s_enc.input > 8192 || s_enc.output <= 0) goto fail;
    if (s_enc.aac && s_enc.input != 4096) goto fail;
    s_enc.pcm = heap_caps_malloc(s_enc.input * (s_enc.mono ? 2 : 1), EXTERNAL_RAM);
    s_enc.encoded = heap_caps_malloc(s_enc.output, EXTERNAL_RAM);
    s_enc.packet = heap_caps_malloc(s_enc.mtu, EXTERNAL_RAM);
    if (!s_enc.pcm || !s_enc.encoded || !s_enc.packet) goto fail;
    atomic_store(&s_route, true);
    ESP_LOGI("bt_music", "%s %u Hz, frame %d, MTU %u", s_enc.aac ? "AAC" : "SBC",
             (unsigned)s_enc.rate, s_enc.input, mtu);
    return true;
fail:
    ESP_LOGE("bt_music", "encoder init failed, codec=%d internal=%u psram=%u", codec->type,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(EXTERNAL_RAM));
    bt_encoder_stop();
    return false;
}

bool bt_encoder_stalled(void)
{
    return s_enc.blocked_since != 0;
}

static void advance_clock(int samples)
{
    int64_t now = esp_timer_get_time();
    if (now - s_enc.due > 30000) s_enc.due = now;
    int64_t duration = (int64_t)samples * 1000000 + s_enc.clock_remainder;
    s_enc.due += duration / s_enc.rate;
    s_enc.clock_remainder = duration % s_enc.rate;
    s_enc.timestamp += samples;
    s_enc.sent_samples += samples;
}

static bool send_packet(int samples)
{
    int64_t now = esp_timer_get_time();
    if (s_enc.due > now + 1000) vTaskDelay(pdMS_TO_TICKS((s_enc.due - now) / 1000));
    esp_a2d_audio_buff_t *packet = esp_a2d_audio_buff_alloc(s_enc.length);
    esp_err_t result = ESP_ERR_NO_MEM;
    if (packet) {
        packet->number_frame = s_enc.frames;
        packet->timestamp = s_enc.timestamp;
        packet->data_len = s_enc.length;
        memcpy(packet->data, s_enc.packet, s_enc.length);
        result = esp_a2d_source_audio_data_send(s_enc.handle, packet);
        if (result == ESP_OK) {
            s_enc.blocked_since = 0;
            advance_clock(samples);
            s_enc.packets++;
            s_enc.length = s_enc.frames = 0;
            return true;
        }
        esp_a2d_audio_buff_free(packet);
    }
    now = esp_timer_get_time();
    if (!s_enc.blocked_since) s_enc.blocked_since = now;
    if (result == ESP_FAIL && now - s_enc.last_wake >= 20000) {
        bta_av_ci_src_data_ready(BTA_AUDIO_CHANNEL);
        s_enc.last_wake = now;
        s_enc.wakes++;
    }
    s_enc.retries++;
    // Keep the original encoded payload and timestamp until accepted.
    // Return to the worker between retries for jack polling and control events.
    if (now - s_enc.blocked_since < 400000) {
        vTaskDelay(pdMS_TO_TICKS(5));
        return true;
    }
    ESP_LOGE("bt_music", "send stalled: %s, retries=%u", esp_err_to_name(result), s_enc.retries);
    return false;
}

bool bt_encoder_pump(void)
{
    int needed = s_enc.input * (s_enc.mono ? 2 : 1);
    if (s_enc.blocked_since) return send_packet(s_enc.frames * needed / 4);
    size_t available = xStreamBufferBytesAvailable(s_fifo);
    int64_t now = esp_timer_get_time();
    if (now >= s_enc.report) {
        if (s_enc.last_report && s_enc.sent_samples) {
            unsigned hz = (uint64_t)s_enc.sent_samples * 1000000 / (now - s_enc.last_report);
            ESP_LOGI("bt_music", "sent=%u/%u samples/s wake=%u", hz, (unsigned)s_enc.rate, s_enc.wakes);
        }
        if (s_enc.encoded_frames)
            ESP_LOGI("bt_music", "encode avg=%u max=%u us", s_enc.encode_us / s_enc.encoded_frames, s_enc.encode_max);
        s_enc.encode_us = s_enc.encode_max = s_enc.encoded_frames = 0;
        s_enc.sent_samples = 0;
        s_enc.last_report = now;
        s_enc.report = now + 5000000;
        unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        ESP_LOGI("bt_music", "%s fifo=%u packets=%u retry=%u dry=%u ram=%u largest=%u min=%u psram=%u stack=%u",
                 s_enc.aac ? "AAC" : "SBC", (unsigned)available, s_enc.packets, s_enc.retries, s_enc.underruns,
                 (unsigned)heap_caps_get_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps),
                 (unsigned)heap_caps_get_minimum_free_size(caps), (unsigned)heap_caps_get_free_size(EXTERNAL_RAM),
                 (unsigned)uxTaskGetStackHighWaterMark(NULL));
    }
    if (available < needed) {
        if (s_enc.frames) return send_packet(s_enc.frames * needed / 4);
        if (s_enc.due && now > s_enc.due + 5000) {
            s_enc.underruns++;
            s_enc.due = 0;
            s_enc.waiting = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
        return true;
    }
    if (!s_enc.due) {
        if (!s_enc.waiting) s_enc.waiting = now;
        if (available < PREBUFFER_BYTES && now - s_enc.waiting < 180000) {
            vTaskDelay(pdMS_TO_TICKS(2));
            return true;
        }
        s_enc.due = now;
    }
    if (xStreamBufferReceive(s_fifo, s_enc.pcm, needed, 0) != needed) return false;
    if (s_enc.mono) {
        int16_t *pcm = (int16_t *)s_enc.pcm;
        for (int frame = 0; frame < needed / 4; frame++) pcm[frame] = (pcm[2 * frame] + pcm[2 * frame + 1]) / 2;
    }
    esp_audio_enc_in_frame_t input = {.buffer = s_enc.pcm, .len = s_enc.input};
    esp_audio_enc_out_frame_t output = {.buffer = s_enc.encoded, .len = s_enc.output};
    int64_t before = esp_timer_get_time();
    esp_audio_err_t error = s_enc.aac ? esp_aac_enc_process(s_enc.codec, &input, &output) :
                                       esp_sbc_enc_process(s_enc.codec, &input, &output);
    unsigned elapsed = esp_timer_get_time() - before;
    s_enc.encoded_frames++;
    s_enc.encode_us += elapsed;
    if (s_enc.encode_max < elapsed) s_enc.encode_max = elapsed;
    if (error == ESP_AUDIO_ERR_OK && s_enc.aac && output.encoded_bytes > s_enc.mtu) {
        ESP_LOGW("bt_music", "AAC frame %u exceeds payload %u at packet %u",
                 (unsigned)output.encoded_bytes, s_enc.mtu, s_enc.packets);
        if (++s_enc.oversize >= 4) return false;
        if (s_enc.bitrate > 114000 && esp_aac_enc_set_bitrate(s_enc.codec, 114000) == ESP_AUDIO_ERR_OK)
            s_enc.bitrate = 114000;
        advance_clock(needed / 4);
        return true;
    }
    if (error != ESP_AUDIO_ERR_OK || output.encoded_bytes > s_enc.mtu - s_enc.length) {
        ESP_LOGE("bt_music", "encode error=%d bytes=%d limit=%u", error, (int)output.encoded_bytes, s_enc.mtu);
        return false;
    }
    if (!output.encoded_bytes) return true;
    s_enc.oversize = 0;
    if (!s_enc.packets && s_enc.aac)
        ESP_LOGI("bt_music", "first AAC frame=%u bitrate=%d", (unsigned)output.encoded_bytes, s_enc.bitrate);
    memcpy(s_enc.packet + s_enc.length, output.buffer, output.encoded_bytes);
    s_enc.length += output.encoded_bytes;
    s_enc.frames++;
    if (!s_enc.aac && s_enc.frames < 8 && s_enc.length + output.encoded_bytes <= s_enc.mtu) return true;
    return send_packet(s_enc.frames * needed / 4);
}
