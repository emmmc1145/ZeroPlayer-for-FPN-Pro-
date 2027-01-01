#include "ui/spectrum_ui.h"
#include "core/music/spectrum.h"
#include <string.h>

static lv_obj_t *s_plot;
static lv_timer_t *s_meter;
static uint8_t heights[SPECTRUM_BANDS], peaks[SPECTRUM_BANDS];
static lv_color_t colors[SPECTRUM_BANDS];
static uint32_t last_pcm;

static void draw_spectrum(lv_event_t *event)
{
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(event);
    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    lv_area_t bounds;
    lv_obj_get_coords(s_plot, &bounds);
    int mid = bounds.y1 + 130;
    for (int i = 0; i < SPECTRUM_BANDS; ++i) {
        int x = bounds.x1 + 11*i, h = heights[i];
        rect.bg_color = colors[i];
        rect.bg_opa = LV_OPA_COVER;
        lv_area_t bar = {x, mid-h-1, x+8, mid};
        lv_draw_rect(ctx, &rect, &bar);
        if (peaks[i] > h + 3) {
            bar.y1 = mid-peaks[i]-2;
            bar.y2 = bar.y1+1;
            lv_draw_rect(ctx, &rect, &bar);
        }
        rect.bg_opa = LV_OPA_50;
        bar.y1 = mid+1;
        bar.y2 = mid+2+h/2;
        lv_draw_rect(ctx, &rect, &bar);
    }
}

static void meter_tick(lv_timer_t *timer)
{
    (void)timer;
    float levels[SPECTRUM_BANDS];
    bool fresh = spectrum_read(levels);
    if (fresh) last_pcm = lv_tick_get();
    else if (lv_tick_elaps(last_pcm) < 85) return;
    bool changed = false;
    for (int i = 0; i < SPECTRUM_BANDS; ++i) {
        int target = fresh ? (int)(levels[i]*124) : 0;
        int h = heights[i], p = peaks[i];
        h += target > h ? (3*(target-h)+3)/4 : -(h-target+3)/4;
        p = p > h+2 ? p-2 : h;
        if (h != heights[i] || p != peaks[i]) changed = true;
        heights[i] = h;
        peaks[i] = p;
    }
    if (changed) lv_obj_invalidate(s_plot);
}

static void plot_deleted(lv_event_t *event)
{
    (void)event;
    lv_timer_delete(s_meter);
    s_meter = NULL;
    s_plot = NULL;
    spectrum_stop();
}

lv_obj_t *spectrum_ui_create(lv_obj_t *parent, int y)
{
    if (s_plot || !spectrum_start()) return NULL;
    last_pcm = 0;
    s_meter = lv_timer_create(meter_tick, 40, NULL);
    if (!s_meter) { spectrum_stop(); return NULL; }
    memset(heights, 0, sizeof(heights));
    memset(peaks, 0, sizeof(peaks));
    for (int i = 0; i < SPECTRUM_BANDS; ++i) {
        lv_color_t a = lv_color_hex(0xff39ca), b = lv_color_hex(0x8760ff);
        lv_color_t c = lv_color_hex(0x00efff);
        colors[i] = i < 20 ? lv_color_mix(b, a, i*255/20) : lv_color_mix(c, b, (i-20)*255/19);
    }
    s_plot = lv_obj_create(parent);
    if (!s_plot) {
        plot_deleted(NULL);
        return NULL;
    }
    lv_obj_remove_style_all(s_plot);
    lv_obj_set_size(s_plot, 440, 200);
    lv_obj_set_pos(s_plot, 10, y);
    lv_obj_set_scrollable(s_plot, false);
    lv_obj_add_event_cb(s_plot, draw_spectrum, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_set_clickable(s_plot, false);
    lv_obj_add_event_cb(s_plot, plot_deleted, LV_EVENT_DELETE, NULL);
    return s_plot;
}
