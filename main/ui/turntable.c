#include "ui/turntable.h"
#include "esp_heap_caps.h"
#include <stdlib.h>
#include <math.h>
#include "ui/player_ui.h"
#include "core/ui/lvgl_port.h"

enum { SIDE = 216, PERIOD = 12000 };
extern const uint8_t plate[] asm("_binary_turntable_rgb565_start");
static const lv_img_dsc_t base = {
    .header = {.cf = LV_IMG_CF_TRUE_COLOR, .w = 460, .h = 460},
    .data_size = 460*460*2, .data = plate
};
static lv_img_dsc_t label = {
    .header = {.cf = LV_IMG_CF_TRUE_COLOR, .w = SIDE, .h = SIDE},
    .data_size = SIDE*SIDE*2
};
extern const uint8_t arm_pixels[] asm("_binary_tonearm_bin_start");
static const lv_img_dsc_t arm_image = {
    .header = {.cf = LV_IMG_CF_TRUE_COLOR_ALPHA, .w = 184, .h = 412},
    .data_size = 184*412*3, .data = arm_pixels
};
enum { ARM_TRAVEL_MS = 620, ARM_SWEEP = 80 };
static lv_obj_t *deck, *disc, *arm;
static uint32_t arm_ms;

// Reverse on the same smooth curve if playback toggles mid-swing.
static bool spinning;
static void move_arm(uint32_t elapsed)
{
    if (spinning) {
        if (!arm_ms) return;
        arm_ms = elapsed >= arm_ms ? 0 : arm_ms - elapsed;
    } else {
        if (arm_ms == ARM_TRAVEL_MS) return;
        arm_ms += elapsed < ARM_TRAVEL_MS - arm_ms ? elapsed : ARM_TRAVEL_MS - arm_ms;
    }
    float t = (float)arm_ms / ARM_TRAVEL_MS;
    lv_img_set_angle(arm, -(int)(ARM_SWEEP * t*t*(3.f - 2.f*t) + 0.5f));
}
static lv_timer_t *timer;
static uint32_t phase, last;
static uint16_t *texture;
static uint8_t edge[SIDE];
static lv_obj_t *panel, *order_icon;

// Fixed circular spans keep rotation inside the same opaque RGB565 rectangle.
static void render(void)
{
    float angle = phase * (6.283185307f / PERIOD);
    int cs = (int)(cosf(angle)*32768), sn = (int)(sinf(angle)*32768);
    uint16_t *dst = (uint16_t *)label.data;
    for (int y=0; y<SIDE; ++y) {
        int x=edge[y], dx=2*x+1-SIDE, dy=2*y+1-SIDE;
        int u=(SIDE<<15)+dx*cs+dy*sn, v=(SIDE<<15)+dy*cs-dx*sn;
        for (int end=SIDE-x; x<end; ++x, u+=2*cs, v-=2*sn)
            dst[y*SIDE+x]=texture[(v>>16)*SIDE+(u>>16)];
    }
    lv_obj_invalidate(disc);
}

void turntable_order(int order)
{
    if (order_icon) lv_label_set_text(order_icon, order==2 ? LV_SYMBOL_SHUFFLE :
                                      order==1 ? LV_SYMBOL_LOOP " 1" : LV_SYMBOL_LOOP);
}

static void action(lv_event_t *e)
{
    if (lvgl_port_touch_moved()) return;
    player_ui_dispatch_action((player_ui_action_t)(intptr_t)lv_event_get_user_data(e));
}

static void build_panel(void)
{
    panel = lv_obj_create(deck);
    lv_obj_remove_style_all(panel);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(panel, 300, 78);
    lv_obj_set_pos(panel, 80, 347);
    lv_obj_set_style_radius(panel, 36, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x101217), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_80, 0);
    lv_obj_set_style_border_color(panel, lv_color_white(), 0);
    lv_obj_set_style_border_opa(panel, LV_OPA_30, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    const char *icons[] = {LV_SYMBOL_PREV, LV_SYMBOL_LOOP, LV_SYMBOL_NEXT};
    const player_ui_action_t keys[] = {PLAYER_UI_ACT_PREV, PLAYER_UI_ACT_ORDER, PLAYER_UI_ACT_NEXT};
    for (int i=0; i<3; ++i) {
        lv_obj_t *btn=lv_obj_create(panel);
        lv_obj_remove_style_all(btn);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(btn, 94, 68);
        lv_obj_align(btn, LV_ALIGN_CENTER, (i-1)*96, 0);
        lv_obj_set_style_radius(btn, 32, 0);
        lv_obj_set_style_bg_color(btn, lv_color_white(), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(btn, LV_OPA_20, LV_STATE_PRESSED);
        lv_obj_add_event_cb(btn, action, LV_EVENT_CLICKED, (void *)(intptr_t)keys[i]);
        lv_obj_t *icon=lv_label_create(btn);
        lv_obj_set_style_text_font(icon, &lv_font_montserrat_26, 0);
        lv_obj_set_style_text_color(icon, lv_color_hex(i==1 ? 0xffcc95 : 0xffffff), 0);
        lv_label_set_text(icon, icons[i]);
        lv_obj_center(icon);
        if (i==1) order_icon=icon;
    }
    lv_obj_set_hidden(panel, true);
}

void turntable_panel(bool toggle)
{
    if (panel) lv_obj_set_hidden(panel, !toggle || !lv_obj_has_flag(panel, LV_OBJ_FLAG_HIDDEN));
}

static void rotate(lv_timer_t *t)
{
    uint32_t elapsed = lv_tick_elaps(last);
    last = lv_tick_get();
    if (lv_obj_has_flag(deck, LV_OBJ_FLAG_HIDDEN) ||
        lv_scr_act() != lv_obj_get_screen(deck)) return;
    move_arm(elapsed);
    if (!spinning) return;
    phase = (phase + elapsed) % PERIOD;
    render();
}

void turntable_cover(const lv_img_dsc_t *src)
{
    if (!disc) return;
    if (!src || !src->data || src->header.cf != LV_IMG_CF_TRUE_COLOR ||
        !src->header.w || !src->header.h) src = &base;
    int w = src->header.w, h = src->header.h;
    int crop = src == &base ? SIDE : (w < h ? w : h);
    const uint16_t *rgb = (const uint16_t *)src->data;
    for (int y=0; y<SIDE; ++y) {
        int sy=(h-crop)/2+y*crop/SIDE;
        for (int x=0; x<SIDE; ++x)
            texture[y*SIDE+x]=rgb[sy*w+(w-crop)/2+x*crop/SIDE];
    }
    phase = 0;
    render();
}

bool turntable_create(lv_obj_t *parent, lv_obj_t *controls)
{
    if (deck) return true;
    label.data = heap_caps_malloc(label.data_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    texture = heap_caps_malloc(label.data_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!label.data || !texture) { turntable_destroy(); return false; }
    for (int y=0; y<SIDE; ++y) {
        int dy=2*y+1-SIDE, x=0;
        while ((2*x+1-SIDE)*(2*x+1-SIDE)+dy*dy >= SIDE*SIDE) ++x;
        edge[y]=x;
        for (x=0; x<SIDE; ++x)
            ((uint16_t *)label.data)[y*SIDE+x]=((const uint16_t *)plate)[(y+122)*460+x+122];
    }
    deck = lv_img_create(parent);
    lv_img_set_src(deck, &base);
    lv_obj_clear_flag(deck, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_to_index(deck, lv_obj_get_index(controls));
    disc = lv_img_create(deck);
    lv_obj_clear_flag(disc, LV_OBJ_FLAG_CLICKABLE);
    lv_img_set_src(disc, &label);
    lv_obj_center(disc);
    arm = lv_img_create(deck);
    lv_obj_clear_flag(arm, LV_OBJ_FLAG_CLICKABLE);
    lv_img_set_src(arm, &arm_image);
    lv_obj_set_pos(arm, 276, 0);
    lv_img_set_pivot(arm, 410-276, 69);
    arm_ms = spinning ? 0 : ARM_TRAVEL_MS;
    lv_img_set_angle(arm, spinning ? 0 : -ARM_SWEEP);
    last = lv_tick_get();
    build_panel();
    timer = lv_timer_create(rotate, 32, NULL);
    return true;
}

void turntable_show(bool visible)
{
    if (deck) lv_obj_set_hidden(deck, !visible);
}

void turntable_play(bool playing) { spinning = playing; }

void turntable_destroy(void)
{
    if (timer) lv_timer_del(timer);
    if (deck) lv_obj_del(deck);
    if (label.data) lv_img_cache_invalidate_src(&label);
    free(texture);
    texture = NULL;
    panel = order_icon = NULL;
    free((void *)label.data);
    label.data = NULL;
    deck = disc = arm = NULL;
    timer = NULL;
}
