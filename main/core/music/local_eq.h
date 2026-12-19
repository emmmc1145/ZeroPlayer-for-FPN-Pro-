#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define EQ_BANDS 5
#define EQ_LIMIT_DB 6

typedef struct {
    int8_t gain[EQ_BANDS];
    bool enabled;
} local_eq_settings_t;

void local_eq_init(void);
local_eq_settings_t local_eq_get(void);
void local_eq_set(local_eq_settings_t settings);
bool local_eq_save(void);
void local_eq_reset_stream(void);
void local_eq_process(int32_t *samples, size_t frames, uint32_t rate, uint8_t channels);
