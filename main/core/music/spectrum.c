#include "core/music/spectrum.h"
#include "esp_heap_caps.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>

#define N 1024
#define MASK (N - 1)
#define TAU 6.28318530718f

// Never wait on the decoder thread. The ring outlives any in-flight callback.
static atomic_bool enabled;
static atomic_flag busy = ATOMIC_FLAG_INIT;
static int16_t ring[N];
static unsigned pos, valid, rate_in, partial;
static int32_t sum;
static bool fresh;

typedef struct {
    float re[N], im[N], window[N], cosine[N/2], sine[N/2];
    unsigned edge[SPECTRUM_BANDS+1], rate;
} analysis_t;
static analysis_t *fft;

bool spectrum_start(void)
{
    fft = heap_caps_calloc(1, sizeof(*fft), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!fft) return false;
    for (unsigned i = 0; i < N; ++i) {
        fft->window[i] = 0.5f - 0.5f * cosf(TAU*i/N);
        if (i < N/2) {
            fft->cosine[i] = cosf(TAU*i/N);
            fft->sine[i] = -sinf(TAU*i/N);
        }
    }
    if (atomic_flag_test_and_set(&busy)) {
        heap_caps_free(fft);
        fft = NULL;
        return false;
    }
    pos = valid = rate_in = partial = sum = 0;
    fresh = false;
    atomic_store(&enabled, true);
    atomic_flag_clear(&busy);
    return true;
}

void spectrum_stop(void)
{
    atomic_store(&enabled, false);
    heap_caps_free(fft);
    fft = NULL;
}

void spectrum_feed(const int32_t *pcm, size_t frames, uint32_t rate, uint8_t channels)
{
    if (!atomic_load(&enabled) || !pcm || !channels || !rate || !frames ||
        atomic_flag_test_and_set(&busy)) return;
    if (rate != rate_in) {
        rate_in = rate;
        pos = valid = partial = sum = 0;
    }
    // Average high-rate PCM into roughly 44-48 kHz windows.
    unsigned step = (rate + 24000) / 48000;
    if (!step) step = 1;
    for (size_t i = 0; i < frames; ++i, pcm += channels) {
        int32_t mono = pcm[0] >> 16;
        if (channels > 1) mono = (mono + (pcm[1] >> 16)) / 2;
        sum += mono;
        if (++partial == step) {
            ring[pos] = sum / (int32_t)step;
            pos = (pos + 1) & MASK;
            if (valid < N) ++valid;
            partial = sum = 0;
        }
    }
    fresh = valid == N;
    atomic_flag_clear(&busy);
}

bool spectrum_read(float *levels)
{
    if (!fft || atomic_flag_test_and_set(&busy)) return false;
    if (!fresh) {
        atomic_flag_clear(&busy);
        return false;
    }
    unsigned rate = rate_in;
    float *re = fft->re, *im = fft->im;
    for (unsigned i = 0; i < N; ++i) re[i] = ring[(pos+i) & MASK];
    fresh = false;
    atomic_flag_clear(&busy);

    if (rate != fft->rate) {
        fft->rate = rate;
        unsigned step = (rate + 24000) / 48000;
        float hz = (float)rate / (step ? step : 1);
        float top = fminf(N/2, 18000.0f*N/hz);
        fft->edge[0] = 1;
        for (unsigned i = 1; i <= SPECTRUM_BANDS; ++i) {
            unsigned bin = roundf(1 + (top-1)*(powf(64, (float)i/SPECTRUM_BANDS)-1)/63);
            fft->edge[i] = bin > fft->edge[i-1] ? bin : fft->edge[i-1]+1;
        }
    }
    // Hann window, bit reversal and in-place radix-2 FFT on the UI thread.
    memset(im, 0, sizeof(fft->im));
    for (unsigned i = 0; i < N; ++i) re[i] *= fft->window[i];
    for (unsigned i = 1, j = 0; i < N; ++i) {
        unsigned bit = N/2;
        while (j & bit) { j ^= bit; bit >>= 1; }
        j ^= bit;
        if (i < j) { float v = re[i]; re[i] = re[j]; re[j] = v; }
    }
    for (unsigned half = 1; half < N; half *= 2) {
        for (unsigned j = 0; j < half; ++j) {
            unsigned k = j * (N/2) / half;
            float c = fft->cosine[k], s = fft->sine[k];
            for (unsigned i = j; i < N; i += 2*half) {
                unsigned q = i + half;
                float x = c*re[q] - s*im[q], y = s*re[q] + c*im[q];
                re[q] = re[i]-x; im[q] = im[i]-y;
                re[i] += x; im[i] += y;
            }
        }
    }
    for (unsigned i = 0; i < SPECTRUM_BANDS; ++i) {
        float power = 0;
        for (unsigned k = fft->edge[i]; k < fft->edge[i+1] && k < N/2; ++k)
            power = fmaxf(power, re[k]*re[k]+im[k]*im[k]);
        float db = 10*log10f(1 + power) - 138.47f;
        levels[i] = fminf(1, fmaxf(0, (db + 68 + 0.26f*i)/68));
    }
    return true;
}
