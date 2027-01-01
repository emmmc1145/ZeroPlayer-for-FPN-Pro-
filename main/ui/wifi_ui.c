#include "wifi_ui.h"
#include "net_panel.h"
#include "core/network/wifi_mgr.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "core/network/wireless_mode.h"
#include "esp_heap_caps.h"
#include <string.h>
#include <stdio.h>
static lv_obj_t *panel, *hint, *list, *ta, *kb;
static lv_timer_t *timer;
static void (*done)(void);
static wifi_ap_record_t *aps, *selected;
static bool waiting, joining, pending_scan, auto_join;
static unsigned retries;
static uint32_t retry_at;
static void close_cb(lv_event_t *e)
{
    if (!panel || lvgl_port_touch_moved()) return;
    lv_timer_del(timer);
    if (kb) lv_keyboard_set_textarea(kb,NULL);
    if (ta) lv_textarea_set_text(ta,"");
    selected = NULL;
    wifi_mgr_release();
    lv_obj_del_async(panel);
    panel = ta = kb = NULL;
    free(aps);
    aps = NULL;
    done();
}
static void input_hide(void)
{
    if (kb) lv_keyboard_set_textarea(kb,NULL);
    if (ta) lv_textarea_set_text(ta,"");
    if (ta) lv_obj_add_flag(ta,LV_OBJ_FLAG_HIDDEN);
    if (kb) lv_obj_add_flag(kb,LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(list,LV_OBJ_FLAG_HIDDEN);
}
static void join_ap(const char *pass)
{
    if (wifi_mgr_busy()) return;
    if (selected->authmode != WIFI_AUTH_OPEN && strlen(pass)<8) {
        lv_label_set_text(hint,"密码至少需要八位");
        return;
    }
    esp_err_t err = wifi_mgr_join((char *)selected->ssid,pass);
    input_hide();
    joining = err == ESP_OK;
    lv_label_set_text(hint,joining ? "正在连接…" : "连接失败，请重试");
}
static void key_cb(lv_event_t *e)
{
    if (lv_event_get_code(e)==LV_EVENT_CANCEL) input_hide();
    else if (lv_event_get_code(e)==LV_EVENT_READY) join_ap(lv_textarea_get_text(ta));
}
static void create_input(void)
{
    ta = lv_textarea_create(panel);
    lv_textarea_set_one_line(ta,true);
    lv_textarea_set_password_mode(ta,true);
    lv_textarea_set_max_length(ta,63);
    lv_obj_set_width(ta,414);
    lv_obj_align(ta,LV_ALIGN_TOP_MID,0,128);
    kb = lv_keyboard_create(panel);
    lv_obj_set_size(kb,456,248);
    lv_obj_align(kb,LV_ALIGN_BOTTOM_MID,0,-6);
    lv_obj_add_event_cb(kb,key_cb,LV_EVENT_ALL,NULL);
}
static void choose(lv_event_t *e)
{
    if (lvgl_port_touch_moved() || waiting || wifi_mgr_busy()) return;
    selected = lv_event_get_user_data(e);
    if (selected->authmode == WIFI_AUTH_OPEN) { join_ap(""); return; }
    if (!kb) create_input();
    lv_label_set_text(hint,(char *)selected->ssid);
    lv_obj_add_flag(list,LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(ta,LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(kb,LV_OBJ_FLAG_HIDDEN);
    lv_keyboard_set_textarea(kb,ta);
}
static void scan(lv_event_t *e)
{
    if (e && lvgl_port_touch_moved()) return;
    if (e) retries = 0;
    input_hide();
    if (wifi_mgr_busy()) {
        pending_scan = !waiting;
        if (pending_scan) lv_label_set_text(hint,"正在连接…");
        return;
    }
    pending_scan = false;
    lv_obj_clean(list);
    esp_err_t err = wifi_mgr_scan();
    waiting = err == ESP_OK;
    if (!waiting) {
        ESP_LOGW("wifi_ui", "scan failed: %s, internal=%u", esp_err_to_name(err),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        if (!wireless_radio_enabled(WIRELESS_WIFI)) {
            lv_label_set_text(hint,"请先打开 Wi-Fi");
            return;
        }
        if (retries++ < 2) {
            pending_scan = true;
            retry_at = lv_tick_get();
            lv_label_set_text(hint,"正在重试扫描…");
            return;
        }
        if (err == ESP_ERR_NO_MEM) {
            lv_label_set_text(hint,"内存不足，请暂停播放后刷新");
            return;
        }
    }
    lv_label_set_text(hint, waiting ? "正在扫描 Wi-Fi…" : "扫描失败，请刷新");
}
static void tick(lv_timer_t *t)
{
    if (wifi_mgr_busy()) return;
    if (pending_scan) { if (lv_tick_elaps(retry_at) >= 600) scan(NULL); return; }
    if (joining) {
        joining = false;
        lv_label_set_text(hint,!wifi_mgr_is_connected() ? "连接失败，请检查密码" :
                          wifi_mgr_save_failed() ? "已连接，保存失败" : "已连接");
    }
    if (!waiting) return;
    waiting = false;
    uint16_t n = 20;
    if (esp_wifi_scan_get_ap_records(&n,aps)!=ESP_OK || !n) {
        esp_wifi_clear_ap_list();
        if (retries++ < 2) {
            pending_scan = true;
            retry_at = lv_tick_get();
            return;
        }
        lv_label_set_text(hint,"未发现网络，请刷新");
        return;
    }
    retries = 0;
    char ssid[33] = {0};
    wifi_mgr_get_ssid(ssid,sizeof(ssid));
    if (wifi_mgr_is_connected()) lv_label_set_text_fmt(hint,"已连接 %s",ssid);
    else lv_label_set_text(hint,"选择网络");
    int rows = 0;
    for (int i=0;i<n;i++) {
        if (!aps[i].ssid[0]) continue;
        int j=0;
        while (j<i && strcmp((char *)aps[j].ssid,(char *)aps[i].ssid)) j++;
        if (j<i) continue;
        char text[72];
        snprintf(text,sizeof(text),"%s   %d dBm%s",aps[i].ssid,aps[i].rssi,aps[i].authmode==WIFI_AUTH_OPEN ? " 开放" : "");
        net_btn(list,4,rows++*61,408,text,choose,&aps[i]);
    }
    ESP_LOGI("wifi_ui", "scan results: %d visible networks", rows);
    if (!rows) lv_label_set_text(hint,"未发现网络，请刷新");
    if (auto_join && !wifi_mgr_is_connected() && wifi_mgr_has_credentials()) {
        joining = wifi_mgr_connect() == ESP_OK;
        if (joining) lv_label_set_text(hint,"正在连接…");
    }
    auto_join = false;
}
bool wifi_ui_list_visible(void)
{
    return panel && !lv_obj_has_flag(list, LV_OBJ_FLAG_HIDDEN);
}

void wifi_ui_show(lv_obj_t *parent,void (*closed)(void))
{
    if (panel) { closed(); return; }
    aps = heap_caps_calloc(20,sizeof(*aps),MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!aps) { closed(); return; }
    timer = lv_timer_create(tick,250,NULL);
    if (!timer) { free(aps); aps = NULL; closed(); return; }
    wifi_mgr_retain();
    done = closed;
    waiting = joining = pending_scan = false;
    panel = net_panel(parent);
    net_btn(panel,24,12,110,"返回",close_cb,NULL);
    net_btn(panel,326,12,110,"刷新",scan,NULL);
    hint = lv_label_create(panel);
    lv_obj_set_width(hint,412);
    lv_label_set_long_mode(hint,LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(hint,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_align(hint,LV_ALIGN_TOP_MID,0,78);
    list = lv_obj_create(panel);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list,416,330);
    lv_obj_align(list,LV_ALIGN_TOP_MID,0,119);
    lv_obj_set_scroll_dir(list,LV_DIR_VER);
    auto_join = !wifi_mgr_is_connected();
    retries = 0;
    scan(NULL);
}

