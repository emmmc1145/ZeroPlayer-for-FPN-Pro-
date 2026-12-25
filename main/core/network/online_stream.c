#include "online_stream.h"
#include "wifi_mgr.h"
#include "wireless_mode.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#define STREAM_CAPACITY (512 * 1024)
#define STREAM_PREFILL (160 * 1024)
#define STREAM_CHUNK 8192

static const char *TAG = "online_stream";

struct online_stream {
    RingbufHandle_t buffer;
    SemaphoreHandle_t ready;
    atomic_uint refs;
    atomic_bool cancel;
    atomic_bool finished;
    atomic_bool failed;
    char url[512];
    char path[208];
};

espaudiocore_format_t online_stream_format(const char *path)
{
    const char *ext = strrchr(path, '.');
    if (ext && !strcasecmp(ext, ".mp3")) return ESPAUDIOCORE_FMT_MP3;
    if (ext && !strcasecmp(ext, ".flac")) return ESPAUDIOCORE_FMT_FLAC;
    if (ext && !strcasecmp(ext, ".aac")) return ESPAUDIOCORE_FMT_AAC;
    if (ext && !strcasecmp(ext, ".wav")) return ESPAUDIOCORE_FMT_WAV;
    return ESPAUDIOCORE_FMT_UNKNOWN;
}

static void release_stream(online_stream_t *stream)
{
    if (atomic_fetch_sub(&stream->refs, 1) != 1) return;
    if (stream->ready) vSemaphoreDelete(stream->ready);
    if (stream->buffer) vRingbufferDeleteWithCaps(stream->buffer);
    free(stream);
}

void online_stream_close(online_stream_t *stream)
{
    atomic_store(&stream->cancel, true);
    release_stream(stream);
}

RingbufHandle_t online_stream_buffer(online_stream_t *stream)
{
    return stream->buffer;
}

bool online_stream_pending(void *arg)
{
    online_stream_t *stream = arg;
    return !atomic_load(&stream->finished) && !atomic_load(&stream->cancel);
}

bool online_stream_failed(online_stream_t *stream)
{
    return atomic_load(&stream->failed);
}

static bool receive_audio(online_stream_t *stream, esp_http_client_handle_t client, char *chunk)
{
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "音频连接失败：%s", esp_err_to_name(err));
        return false;
    }
    int64_t length = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status != 200 || length < 0 || atomic_load(&stream->cancel)) {
        ESP_LOGW(TAG, "HTTP %d", status);
        return false;
    }
    // Poll cancellation between reads while tolerating a 10 s network stall.
    esp_http_client_set_timeout_ms(client, 250);
    unsigned timeouts = 0;
    char temp[232];
    snprintf(temp, sizeof(temp), "%s.%p.part", stream->path, (void *)stream);
    FILE *cache = fopen(temp, "wb");
    char *cache_buf = cache ? heap_caps_malloc(32768, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    if (cache_buf) setvbuf(cache, cache_buf, _IOFBF, 32768);
    size_t received = 0;
    bool complete = false;
    while (wireless_radio_enabled(WIRELESS_WIFI) && !atomic_load(&stream->cancel)) {
        int count = esp_http_client_read(client, chunk, STREAM_CHUNK);
        if (count == -ESP_ERR_HTTP_EAGAIN && ++timeouts < 40) continue;
        timeouts = 0;
        if (count <= 0) {
            complete = count == 0 && received > 0 && esp_http_client_is_complete_data_received(client);
            break;
        }
        while (wireless_radio_enabled(WIRELESS_WIFI) && !atomic_load(&stream->cancel) &&
               xRingbufferSend(stream->buffer, chunk, count, pdMS_TO_TICKS(50)) != pdTRUE) {}
        if (!wireless_radio_enabled(WIRELESS_WIFI) || atomic_load(&stream->cancel)) break;
        received += count;
        if (received >= STREAM_PREFILL && received - count < STREAM_PREFILL) {
            ESP_LOGI(TAG, "预缓冲完成 %u / %lld B", (unsigned)received, (long long)length);
            xSemaphoreGive(stream->ready);
        }
        if (cache && fwrite(chunk, 1, count, cache) != (size_t)count) {
            fclose(cache);
            cache = NULL;
            remove(temp);
            ESP_LOGW(TAG, "缓存写入失败，继续流播");
        }
        if (length > 0 && received == length) {
            complete = esp_http_client_is_complete_data_received(client);
            break;
        }
    }
    if (cache) {
        if (fclose(cache) != 0 || !complete || atomic_load(&stream->cancel) || rename(temp, stream->path) != 0) {
            remove(temp);
        } else {
            ESP_LOGI(TAG, "缓存完成 %u B", (unsigned)received);
        }
    }
    free(cache_buf);
    return complete;
}

static void stream_task(void *arg)
{
    online_stream_t *stream = arg;
    esp_http_client_config_t config = {
        .url = stream->url,
        .timeout_ms = 10000,
        .addr_type = HTTP_ADDR_TYPE_INET,
        .user_agent = "ESP32-S31/1.0",
        .buffer_size = 4096,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    char *chunk = heap_caps_malloc(STREAM_CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool success = client && chunk && receive_audio(stream, client, chunk);
    if (!success && !atomic_load(&stream->cancel)) {
        ESP_LOGW(TAG, "音频流中断");
        atomic_store(&stream->failed, true);
    }
    atomic_store(&stream->finished, true);
    xSemaphoreGive(stream->ready);
    if (client) esp_http_client_cleanup(client);
    free(chunk);
    release_stream(stream);
    wifi_mgr_release();
    vTaskDeleteWithCaps(NULL);
}

online_stream_t *online_stream_open(const char *url, const char *path)
{
    if (!wireless_radio_enabled(WIRELESS_WIFI)) return NULL;
    online_stream_t *stream = heap_caps_calloc(1, sizeof(*stream), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!stream) return NULL;
    atomic_init(&stream->refs, 1);
    atomic_init(&stream->cancel, false);
    atomic_init(&stream->finished, false);
    atomic_init(&stream->failed, false);
    strlcpy(stream->url, url, sizeof(stream->url));
    strlcpy(stream->path, path, sizeof(stream->path));
    stream->ready = xSemaphoreCreateBinary();
    stream->buffer = xRingbufferCreateWithCaps(STREAM_CAPACITY, RINGBUF_TYPE_BYTEBUF,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!stream->ready || !stream->buffer) {
        release_stream(stream);
        return NULL;
    }
    atomic_fetch_add(&stream->refs, 1);
    wifi_mgr_retain();
    if (xTaskCreateWithCaps(stream_task, "online_rx", 8192, stream, 4, NULL,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        wifi_mgr_release();
        release_stream(stream);
        release_stream(stream);
        return NULL;
    }
    if (xSemaphoreTake(stream->ready, pdMS_TO_TICKS(18000)) != pdTRUE || online_stream_failed(stream)) {
        online_stream_close(stream);
        return NULL;
    }
    return stream;
}
