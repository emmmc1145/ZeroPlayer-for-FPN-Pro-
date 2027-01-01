#pragma once
#include <stdbool.h>

void music_theme_load(void);
bool music_vinyl(void);
bool music_set_vinyl(bool enabled);
bool music_theme_set(bool md3);
bool music_theme_md3(void);

#define UI_THEME(classic, material) (music_theme_md3() ? (material) : (classic))

/* Material 3 dark scheme. Keep all values in RGB888 for lv_color_hex. */
#define MUSIC_BG          UI_THEME(0x000000, 0x141218)
#define MUSIC_INACTIVE    UI_THEME(0x10161D, 0x1D1B20)
#define MUSIC_SURFACE     UI_THEME(0x151F29, 0x242129)
#define MUSIC_HIGH        0x302D36
#define MUSIC_LINE        UI_THEME(0x283947, 0x49454F)
#define MUSIC_PRESSED     UI_THEME(0x284055, 0x413B50)
#define MUSIC_WHITE       UI_THEME(0xF3F8FC, 0xE6E0E9)
#define MUSIC_MUTED       UI_THEME(0xA2B4C5, 0xCAC4D0)
#define MUSIC_DIM         UI_THEME(0x76899B, 0xA39DAA)
#define MUSIC_PRIMARY     UI_THEME(0x69F1C6, 0xD0BCFF)
#define MUSIC_INK         UI_THEME(0x092821, 0x381E72)
#define MUSIC_SELECTED    UI_THEME(0x174A47, 0x4F378B)
#define MUSIC_ON_SELECTED 0xEADDFF
#define MUSIC_SECONDARY   UI_THEME(0x87C9FF, 0xCCC2DC)
#define MUSIC_SECONDARY_BG 0x4A4458
#define MUSIC_TERTIARY    UI_THEME(0xC4ACFF, 0xEFB8C8)
#define MUSIC_TERTIARY_BG 0x633B48

/* Compatibility names for existing screens. */
#define MUSIC_MINT MUSIC_PRIMARY
#define MUSIC_SKY MUSIC_SECONDARY
#define MUSIC_LILAC MUSIC_TERTIARY
