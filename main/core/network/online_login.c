#include "online_login.h"
#include "online_api.h"
#include "wifi_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdio.h>
#include <time.h>
#include "esp_timer.h"

#include <errno.h>
#include <stdatomic.h>
#include "core/hardware/sd_card.h"

#define COOKIE_FILE SD_CARD_MOUNT_POINT "/netease." ONLINE_API_HOST ".cookie"
#define COOKIE_TMP COOKIE_FILE ".tmp"
static atomic_bool saved;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static unsigned generation;
static int status;
static char qr[192], session[3072];
static bool running, pending;
static char account[128];
static int64_t expires;

static bool valid_cookie(const char *s)
{
    if (!strstr(s,"MUSIC_U=")) return false;
    for (; *s; ++s) if ((unsigned char)*s < 32 || *s == 127) return false;
    return true;
}

bool online_login_saved(void) { return atomic_load(&saved); }

/* Called once after mount, before starting the UI. */
void online_login_restore(void)
{
    remove(COOKIE_TMP);
    FILE *f = fopen(COOKIE_FILE, "rb");
    if (!f) return;
    size_t n = fread(session, 1, sizeof(session), f);
    bool ok = !ferror(f) && n && n < sizeof(session) && !memchr(session, 0, n);
    fclose(f);
    if (ok && valid_cookie(session)) atomic_store(&saved, true);
    else memset(session, 0, sizeof(session));
}

static bool save_cookie(const char *s)
{
    FILE *f = fopen(COOKIE_TMP, "wb");
    if (!f) return false;
    size_t n = strlen(s);
    bool ok = fwrite(s, 1, n, f) == n;
    if (fclose(f) == 0 && ok && (remove(COOKIE_FILE) == 0 || errno == ENOENT)
        && rename(COOKIE_TMP, COOKIE_FILE) == 0) return true;
    remove(COOKIE_TMP);
    return false;
}

bool online_login_is_logged_in(void)
{
    portENTER_CRITICAL(&lock);
    bool ok = session[0] != 0;
    portEXIT_CRITICAL(&lock);
    return ok;
}
void online_login_cancel(void)
{
    portENTER_CRITICAL(&lock);
    ++generation;
    pending=false;
    qr[0] = 0;
    status = 0;
    portEXIT_CRITICAL(&lock);
}
bool online_login_logout(void)
{
    if (atomic_load(&saved) && remove(COOKIE_FILE) != 0 && errno != ENOENT) return false;
    atomic_store(&saved, false);
    online_login_cancel();
    portENTER_CRITICAL(&lock);
    memset(session, 0, sizeof(session));
    account[0]=0;
    portEXIT_CRITICAL(&lock);
    return true;
}
esp_err_t online_login_attach(esp_http_client_handle_t client)
{
    if (!online_login_is_logged_in()) return ESP_OK;
    char *copy = malloc(sizeof(session));
    if (!copy) return ESP_ERR_NO_MEM;
    portENTER_CRITICAL(&lock);
    memcpy(copy, session, sizeof(session));
    portEXIT_CRITICAL(&lock);
    esp_err_t err = copy[0] ? esp_http_client_set_header(client, "Cookie", copy) : ESP_OK;
    free(copy);
    return err;
}
int online_login_status(char *url, size_t len, int *seconds)
{
    portENTER_CRITICAL(&lock);
    int code = session[0] ? 803 : status;
    strlcpy(url, code==803 ? account : qr, len);
    int64_t remaining = expires-esp_timer_get_time();
    *seconds = code==803 ? (running ? -1 : 0) : remaining>0 ? (int)((remaining+999999)/1000000) : 0;
    portEXIT_CRITICAL(&lock);
    return code;
}
static bool publish(unsigned gen, int code, const char *url, const char *cookie)
{
    portENTER_CRITICAL(&lock);
    bool active = gen == generation;
    if (active) {
        status = code;
        if (url && !qr[0]) expires=esp_timer_get_time()+150000000LL;
        if (url) strlcpy(qr, url, sizeof(qr));
        if (cookie) strlcpy(session, cookie, sizeof(session));
    }
    portEXIT_CRITICAL(&lock);
    return active;
}
static bool current(unsigned gen)
{
    portENTER_CRITICAL(&lock);
    bool ok = gen == generation;
    portEXIT_CRITICAL(&lock);
    return ok;
}

static void authorize(unsigned gen)
{
    char key[128] = {0}, url[192];
    if (time(NULL)<1700000000) {
        publish(gen,1,NULL,NULL);
        wifi_mgr_request_time();
        for (int n=0; time(NULL)<1700000000 && n<30; ++n) {
            if (!current(gen)) return;
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        if (time(NULL)<1700000000) { publish(gen,-3,NULL,NULL); return; }
    }
    for (int n=0; n<2; ++n) {
        if (!publish(gen,n ? 2 : 0,NULL,NULL)) return;
        key[0]=0;
        if (online_qr_request(NULL,key,sizeof(key)) == 801 && key[0] &&
            strspn(key,"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-")==strlen(key)) break;
        if (n) { publish(gen,-1,NULL,NULL); return; }
        vTaskDelay(pdMS_TO_TICKS(800));
    }
    snprintf(url,sizeof(url),"https://music.163.com/login?codekey=%s",key);
    char *result = calloc(1,sizeof(session));
    if (!result) { publish(gen,-1,NULL,NULL); return; }
    int code = 801, failures = 0;
    int64_t deadline = esp_timer_get_time()+150000000LL;
    while (current(gen)) {
        if (esp_timer_get_time() >= deadline) { code=800; break; }
        if (!publish(gen,code,url,NULL)) break;
        vTaskDelay(pdMS_TO_TICKS(2000));
        if (!current(gen)) break;
        if (esp_timer_get_time() >= deadline) { code=800; break; }
        int reply = online_qr_request(key,result,sizeof(session));
        if (reply == 800 || reply == 803 || reply == -4) { code=reply; break; }
        if (reply == 801 || reply == 802) { code=reply; failures=0; }
        else if (++failures>=3) { code=-1; break; }
        else code=804;
    }
    if (code==803 && !valid_cookie(result)) code=-4;
    if (code==803 && publish(gen,802,NULL,NULL)) {
        bool stored = save_cookie(result);
        atomic_store(&saved,stored);
        if (!publish(gen,803,NULL,result) && stored) {
            remove(COOKIE_FILE);
            atomic_store(&saved,false);
        }
    } else if (code!=803) publish(gen,code,NULL,NULL);
    free(result);
}

// Only one HTTPS worker. Refresh supersedes any in-flight response.
static void login_worker(void *arg)
{
    for (;;) {
        portENTER_CRITICAL(&lock);
        if (!pending) {
            running=false;
            portEXIT_CRITICAL(&lock);
            break;
        }
        unsigned gen=generation;
        pending=false;
        bool profile_only=session[0]!=0;
        portEXIT_CRITICAL(&lock);
        if (!profile_only) authorize(gen);
        if (current(gen) && online_login_is_logged_in() && wifi_mgr_is_connected()) {
            char name[128]={0};
            online_account_info(name,sizeof(name),false);
            if (!name[0] && current(gen)) online_account_info(name,sizeof(name),true);
            portENTER_CRITICAL(&lock);
            if (gen==generation && session[0] && name[0]) strlcpy(account,name,sizeof(account));
            portEXIT_CRITICAL(&lock);
        }
    }
    wifi_mgr_release();
    vTaskDelete(NULL);
}

void online_login_start(void)
{
    portENTER_CRITICAL(&lock);
    ++generation;
    pending=true;
    status=session[0] ? 803 : 0;
    qr[0]=0;
    if (running) { portEXIT_CRITICAL(&lock); return; }
    running=true;
    portEXIT_CRITICAL(&lock);
    wifi_mgr_retain();
    if (xTaskCreate(login_worker,"qr_auth",10240,NULL,3,NULL) != pdPASS) {
        wifi_mgr_release();
        portENTER_CRITICAL(&lock);
        running=pending=false;
        status=-1;
        portEXIT_CRITICAL(&lock);
    }
}
