#include "login_ui.h"
#include "net_panel.h"
#include "core/network/online_api.h"
#include "core/network/online_login.h"
#include "core/network/wifi_mgr.h"
#include <string.h>
static lv_obj_t *panel, *hint, *qr, *action;
static lv_timer_t *timer;
static void (*done)(void);
static int last;
static bool waiting_wifi;
static void close_cb(lv_event_t *e)
{
    if (!panel || lvgl_port_touch_moved()) return;
    online_login_cancel();
    wifi_mgr_release();
    lv_timer_del(timer);
    lv_obj_del_async(panel);
    panel = NULL;
    done();
}
static void start(lv_event_t *e)
{
    if (lvgl_port_touch_moved()) return;
    if (online_login_is_logged_in()) {
        if (online_login_logout()) close_cb(e);
        else lv_label_set_text(hint,"删除失败，请检查 TF 卡后重试");
        return;
    }
    lv_obj_add_flag(action,LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(qr,LV_OBJ_FLAG_HIDDEN);
    last = -99;
    waiting_wifi = !wifi_mgr_is_connected();
    if (waiting_wifi) {
        wifi_mgr_connect();
        lv_label_set_text(hint,"正在连接 Wi-Fi…");
    } else {
        online_login_start();
    }
}
static void refresh(lv_timer_t *t)
{
    if (waiting_wifi) {
        if (wifi_mgr_busy()) return;
        if (!wifi_mgr_is_connected()) {
            lv_label_set_text(hint,"请先连接 Wi-Fi，再扫码登录");
            lv_obj_clear_flag(action,LV_OBJ_FLAG_HIDDEN);
            return;
        }
        waiting_wifi = false;
        online_login_start();
    }
    char url[192];
    int code = online_login_status(url,sizeof(url));
    if (online_login_is_logged_in()) code = 803;
    if (last == code) return;
    last = code;
    const char *text = "正在获取二维码";
    if (code == 801 || code == 802) {
        if (lv_qrcode_update(qr,url,strlen(url)) == LV_RES_OK) {
            lv_obj_clear_flag(qr,LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(hint,code==801 ? "请用网易云音乐扫码" : "请在手机上确认");
            return;
        }
        code = -1;
    }
    lv_obj_add_flag(qr,LV_OBJ_FLAG_HIDDEN);
    if (code == 1) text = "正在同步时间";
    else if (code != 0) {
        text = code==803 ? (online_login_saved() ? "已登录（已保存至 TF 卡）" : "已登录（仅本次开机有效）") : code==800 ? "二维码已过期" : code==-2 ? "上次请求结束中，请稍后重试" : "登录失败，请检查网络和时间";
        lv_label_set_text(lv_obj_get_child(action,0),code==803 ? "退出登录" : "重新获取");
        lv_obj_clear_flag(action,LV_OBJ_FLAG_HIDDEN);
    }
    lv_label_set_text(hint,text);
}
void login_ui_show(lv_obj_t *parent,void (*closed)(void))
{
    wifi_mgr_retain();
    waiting_wifi = false;
    done = closed;
    panel = net_panel(parent);
    net_btn(panel,28,14,108,"返回",close_cb,NULL);
    lv_obj_t *host = lv_label_create(panel);
    lv_label_set_text(host, ONLINE_API_HOST);
    lv_obj_set_style_text_font(host,&lv_font_montserrat_26,0);
    lv_obj_align(host,LV_ALIGN_TOP_RIGHT,-24,26);
    qr = lv_qrcode_create(panel,228,lv_color_black(),lv_color_white());
    lv_obj_center(qr);
    lv_obj_set_style_outline_width(qr,18,0);
    lv_obj_set_style_outline_color(qr,lv_color_white(),0);
    lv_obj_add_flag(qr,LV_OBJ_FLAG_HIDDEN);
    hint = lv_label_create(panel);
    lv_obj_align(hint,LV_ALIGN_BOTTOM_MID,0,-40);
    action = net_btn(panel,130,203,200,"扫码登录",start,NULL);
    last = -99;
    timer = lv_timer_create(refresh,300,NULL);
    if (!timer) {
        lv_obj_del_async(panel);
        panel = NULL;
        wifi_mgr_release();
        done();
        return;
    }
    if (!online_login_is_logged_in()) start(NULL);
    refresh(timer);
}
