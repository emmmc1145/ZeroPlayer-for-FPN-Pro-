#include "login_ui.h"
#include "net_panel.h"
#include "core/network/online_api.h"
#include "core/network/online_login.h"
#include "core/network/wifi_mgr.h"
#include <string.h>

static lv_obj_t *panel, *hint, *qr, *action, *info, *cancel, *confirm, *retry;
static lv_timer_t *timer;
static void (*done)(void);
static int last, previous_seconds;
static bool waiting_wifi, confirming, fresh, signed_out;
static uint32_t wifi_started;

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

static void button(const char *s)
{
    lv_label_set_text(lv_obj_get_child(action,0),s);
    lv_obj_set_hidden(action,false);
}

static void reload_account(lv_event_t *e)
{
    if (lvgl_port_touch_moved() || confirming || !online_login_is_logged_in()) return;
    if (!wifi_mgr_is_connected()) {
        wifi_mgr_connect();
        lv_label_set_text(hint,"请连接 Wi-Fi 后重试");
        return;
    }
    lv_label_set_text(hint,"已登录");
    online_login_start();
}

static void refresh(lv_timer_t *t)
{
    if (confirming || signed_out) return;
    if (waiting_wifi) {
        if (!wifi_mgr_is_connected()) {
            if (wifi_mgr_busy() && lv_tick_elaps(wifi_started)<30000) return;
            lv_label_set_text(hint,"请先连接 Wi-Fi，再扫码登录");
            button("重新连接");
            return;
        }
        waiting_wifi = false;
        lv_obj_set_hidden(action,true);
        online_login_start();
    }
    char data[192];
    int seconds;
    int code=online_login_status(data,sizeof(data),&seconds);
    if (code==803) {
        if (last!=803) {
            lv_obj_set_hidden(qr,true);
            lv_label_set_text(hint,fresh ? "登录成功" : "已登录");
            button("退出登录");
            last=803;
        }
        lv_obj_set_hidden(retry, data[0] || seconds<0);
        char buf[256];
        lv_snprintf(buf,sizeof(buf),"%s\n\n%s",data[0] ? data : seconds<0 ? "正在加载账号信息" : "暂未获取到账号信息",
                    online_login_saved() ? "登录信息已保存至 TF 卡" : "仅本次开机有效");
        if (strcmp(lv_label_get_text(info),buf)) lv_label_set_text(info,buf);
        return;
    }
    bool active=code==801 || code==802 || code==804;
    if (active && !seconds) { code=800; active=false; }
    if (code==last && (!active || seconds==previous_seconds)) return;
    previous_seconds=seconds;
    last=code;
    if (active && lv_obj_has_flag(qr,LV_OBJ_FLAG_HIDDEN)) {
        if (lv_qrcode_update(qr,data,strlen(data))==LV_RES_OK)
            lv_obj_set_hidden(qr,false);
        else {
            online_login_cancel();
            signed_out=true;
            lv_label_set_text(hint,"二维码生成失败");
            button("刷新二维码");
            return;
        }
    }
    if (active) {
        lv_label_set_text_fmt(hint,"%s  %d 秒",code==802 ? "请在手机上确认" :
                             code==804 ? "网络波动，正在重试" : "请用网易云音乐扫码",seconds);
        if (lv_obj_has_flag(action,LV_OBJ_FLAG_HIDDEN)) button("刷新二维码");
        return;
    }
    lv_obj_set_hidden(qr,true);
    lv_obj_set_hidden(action,true);
    const char *msg="正在获取二维码";
    if (code==1) msg="正在同步时间";
    else if (code==2) msg="获取失败，正在重试";
    else if (code!=0) {
        msg=code==800 ? "二维码已过期" : code==-3 ? "时间同步超时" :
            code==-4 ? "未取得有效登录凭证" : "登录请求失败，请检查网络";
        button("刷新二维码");
    }
    lv_label_set_text(hint,msg);
}

static void start(lv_event_t *e)
{
    if (e && lvgl_port_touch_moved()) return;
    if (online_login_is_logged_in()) {
        if (last!=803) { refresh(timer); return; }
        confirming=true;
        lv_obj_set_hidden(retry,true);
        lv_obj_set_hidden(action,true);
        lv_label_set_text(hint,"确认退出登录？");
        lv_label_set_text(info,"将清除此播放器上的登录信息");
        lv_obj_set_hidden(cancel,false);
        lv_obj_set_hidden(confirm,false);
        return;
    }
    signed_out=false;
    fresh=true;
    last=-99;
    lv_label_set_text(info,"");
    lv_obj_set_hidden(action,true);
    lv_obj_set_hidden(qr,true);
    waiting_wifi=!wifi_mgr_is_connected();
    if (waiting_wifi) {
        wifi_started=lv_tick_get();
        wifi_mgr_connect();
        lv_label_set_text(hint,"正在连接 Wi-Fi");
    } else {
        online_login_start();
        refresh(timer);
    }
}

static void decision(lv_event_t *e)
{
    if (!confirming || lvgl_port_touch_moved()) return;
    bool leave=lv_event_get_target(e)==confirm;
    if (leave && !online_login_logout()) {
        lv_label_set_text(info,"清除失败，请检查 TF 卡后重试");
        return;
    }
    confirming=false;
    lv_obj_set_hidden(cancel,true);
    lv_obj_set_hidden(confirm,true);
    last=-99;
    if (!leave) { fresh=false; refresh(timer); return; }
    signed_out=true;
    lv_label_set_text(hint,"已退出登录");
    lv_label_set_text(info,"");
    button("重新登录");
}

void login_ui_show(lv_obj_t *parent,void (*closed)(void))
{
    wifi_mgr_retain();
    waiting_wifi=confirming=fresh=signed_out=false;
    done=closed;
    panel=net_panel(parent);
    net_btn(panel,24,14,108,"返回",close_cb,NULL);
    lv_obj_t *host=lv_label_create(panel);
    lv_label_set_text(host,ONLINE_API_HOST);
    lv_obj_set_style_text_font(host,&lv_font_montserrat_24,0);
    lv_obj_align(host,LV_ALIGN_TOP_RIGHT,-24,26);
    hint=lv_label_create(panel);
    lv_obj_set_style_text_color(hint,lv_color_hex(MUSIC_MINT),0);
    lv_obj_align(hint,LV_ALIGN_TOP_MID,0,79);
    info=lv_label_create(panel);
    lv_obj_set_width(info,412);
    lv_obj_set_style_text_align(info,LV_TEXT_ALIGN_CENTER,0);
    lv_label_set_text(info,"");
    lv_obj_center(info);
    qr=lv_qrcode_create(panel,220,lv_color_black(),lv_color_white());
    lv_obj_align(qr,LV_ALIGN_CENTER,0,15);
    lv_obj_set_style_outline_width(qr,18,0);
    lv_obj_set_style_outline_color(qr,lv_color_white(),0);
    lv_obj_set_hidden(qr,true);
    action=net_btn(panel,120,388,220,"扫码登录",start,NULL);
    retry=net_btn(panel,120,314,220,"重新加载",reload_account,NULL);
    lv_obj_set_hidden(retry,true);
    cancel=net_btn(panel,36,388,176,"取消",decision,NULL);
    confirm=net_btn(panel,248,388,176,"确认退出",decision,NULL);
    lv_obj_set_hidden(cancel,true);
    lv_obj_set_hidden(confirm,true);
    last=-99;
    timer=lv_timer_create(refresh,250,NULL);
    if (!timer) {
        lv_obj_del_async(panel);
        panel=NULL;
        wifi_mgr_release();
        done();
        return;
    }
    if (!online_login_is_logged_in()) start(NULL);
    else {
        if (wifi_mgr_is_connected()) online_login_start();
        refresh(timer);
    }
}
