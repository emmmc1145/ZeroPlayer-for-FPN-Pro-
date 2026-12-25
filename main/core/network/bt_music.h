#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BT_MUSIC_DEVICES 24
#define BT_SAVED_DEVICES 5
typedef enum {
    BT_IDLE, BT_STARTING, BT_SCANNING, BT_CONNECTING, BT_CONNECTED,
    BT_STREAMING, BT_STOPPING, BT_FAILED, BT_RETRYING
} bt_music_state_t;

typedef struct {
    uint8_t address[6];
    char name[80];
} bt_music_device_t;

typedef struct {
    bt_music_state_t state;
    bool aac;
    bool audio_error, fallback;
    unsigned count, revision;
    bool auto_connect, automatic, save_error;
    unsigned saved_count;
    bt_music_device_t peer, saved[BT_SAVED_DEVICES];
    bt_music_device_t devices[BT_MUSIC_DEVICES];
} bt_music_view_t;

void bt_music_snapshot(bt_music_view_t *view);
bool bt_music_restore(void);
bool bt_music_set_enabled(bool enabled);
bool bt_music_shutting_down(void);
bool bt_music_toggle_auto(void);
bool bt_music_scan(void);
bool bt_music_connect(const bt_music_device_t *device);
bool bt_music_stop(void);
bool bt_music_prefers_aac(void);
bool bt_music_prefer(bool aac);
bool bt_music_local_pcm(int32_t *samples, size_t frames, uint32_t rate, uint8_t channels);
bool bt_music_pcm(int32_t *samples, size_t frames, uint32_t rate, uint8_t channels);
