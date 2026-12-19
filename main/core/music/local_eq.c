#include "core/music/local_eq.h"

#include <math.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include "esp_log.h"
#include "nvs.h"

typedef struct {
    float first, second;
} filter_memory_t;

typedef struct {
    float a1, a2, a3;
    float mix, target;
    filter_memory_t memory[2];
} peak_filter_t;

static const unsigned s_hz[EQ_BANDS] = {80, 250, 1000, 4000, 12000};
static atomic_uint s_settings;
static uint32_t s_saved;
static peak_filter_t s_filters[EQ_BANDS];
static uint32_t s_rate;
static uint32_t s_applied;
static float s_level;

static local_eq_settings_t unpack(uint32_t value)
{
    local_eq_settings_t settings = {.enabled = (value & 1u) != 0};
    for (int band = 0; band < EQ_BANDS; ++band) {
        int gain = (value >> (1 + 4 * band)) & 15;
        if (gain > 7) gain -= 16;
        settings.gain[band] = abs(gain) <= EQ_LIMIT_DB ? gain : 0;
    }
    return settings;
}

local_eq_settings_t local_eq_get(void)
{
    return unpack(atomic_load(&s_settings));
}

void local_eq_set(local_eq_settings_t settings)
{
    uint32_t value = settings.enabled;
    for (int band = 0; band < EQ_BANDS; ++band) {
        int gain = settings.gain[band];
        if (abs(gain) > EQ_LIMIT_DB) return;
        value |= ((uint32_t)gain & 15u) << (1 + 4 * band);
    }
    atomic_store(&s_settings, value);
}

void local_eq_init(void)
{
    nvs_handle_t handle;
    uint32_t value = 0;
    if (nvs_open("ui", NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_u32(handle, "local_eq", &value);
        nvs_close(handle);
    }
    local_eq_set(unpack(value));
    s_saved = atomic_load(&s_settings);
}

bool local_eq_save(void)
{
    uint32_t value = atomic_load(&s_settings);
    if (value == s_saved) return true;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("ui", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u32(handle, "local_eq", value);
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err == ESP_OK) s_saved = value;
    else ESP_LOGW("local_eq", "保存 EQ 失败: %s", esp_err_to_name(err));
    return err == ESP_OK;
}

void local_eq_reset_stream(void)
{
    memset(s_filters, 0, sizeof(s_filters));
    s_rate = 0;
    s_applied = 0;
    s_level = 1.0f;
}

static float configure(uint32_t value, uint32_t rate)
{
    local_eq_settings_t settings = unpack(value);
    int max_boost = 0;
    int total_boost = 0;
    for (int band = 0; band < EQ_BANDS; ++band) {
        peak_filter_t *filter = &s_filters[band];
        int gain = settings.enabled ? settings.gain[band] : 0;
        if (!gain || s_hz[band] * 2 >= rate) {
            filter->target = 0;
            continue;
        }
        if (gain > max_boost) max_boost = gain;
        if (gain > 0) total_boost += gain;
        float amplitude = powf(10.0f, gain / 40.0f);
        float warped = tanf(3.14159265f * s_hz[band] / rate);
        float damping = 1.0f / (1.1f * amplitude);
        filter->a1 = 1.0f / (1.0f + warped * (warped + damping));
        filter->a2 = warped * filter->a1;
        filter->a3 = warped * filter->a2;
        filter->target = damping * (amplitude * amplitude - 1.0f);
    }
    float headroom = max_boost + 0.15f * (total_boost - max_boost);
    return powf(10.0f, -headroom / 20.0f);
}

void local_eq_process(int32_t *samples, size_t frames, uint32_t rate, uint8_t channels)
{
    if (!frames || !rate || !channels || channels > 2) return;
    uint32_t value = atomic_load(&s_settings);
    if (!(value & 1u)) value = 0;
    if (s_rate != rate) {
        local_eq_reset_stream();
        s_rate = rate;
    }
    if (!value && !s_applied) return;
    float target = s_level;
    if (value != s_applied) {
        target = configure(value, rate);
        s_applied = value;
    }
    int active[EQ_BANDS];
    int count = 0;
    float increments[EQ_BANDS];
    float level_step = (target - s_level) / frames;
    for (int band = 0; band < EQ_BANDS; ++band) {
        peak_filter_t *filter = &s_filters[band];
        if (filter->target == 0 && filter->mix == 0) continue;
        increments[band] = (filter->target - filter->mix) / frames;
        active[count++] = band;
    }
    if (!count) return;
    for (size_t frame = 0; frame < frames; ++frame) {
        s_level += level_step;
        for (int index = 0; index < count; ++index) {
            int band = active[index];
            s_filters[band].mix += increments[band];
        }
        for (int channel = 0; channel < channels; ++channel) {
            float signal = (float)*samples * s_level;
            for (int index = 0; index < count; ++index) {
                peak_filter_t *filter = &s_filters[active[index]];
                filter_memory_t *state = &filter->memory[channel];
                float delta = signal - state->second;
                float bandpass = filter->a1 * state->first + filter->a2 * delta;
                float lowpass = state->second + filter->a2 * state->first + filter->a3 * delta;
                state->first = 2.0f * bandpass - state->first;
                state->second = 2.0f * lowpass - state->second;
                signal += filter->mix * bandpass;
            }
            *samples++ = signal >= 2147483648.0f ? INT32_MAX :
                         signal <= -2147483648.0f ? INT32_MIN : (int32_t)signal;
        }
    }
    s_level = target;
    for (int index = 0; index < count; ++index) {
        peak_filter_t *filter = &s_filters[active[index]];
        filter->mix = filter->target;
        if (!filter->mix) memset(filter->memory, 0, sizeof(filter->memory));
    }
}
