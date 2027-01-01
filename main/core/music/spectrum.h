#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define SPECTRUM_BANDS 40
bool spectrum_start(void);
void spectrum_stop(void);
void spectrum_feed(const int32_t *pcm, size_t frames, uint32_t rate, uint8_t channels);
bool spectrum_read(float *levels);
