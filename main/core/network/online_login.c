#include "online_login.h"
#include "wifi_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdio.h>
#include <time.h>

/* 登录态只在本次开机期间保留。锁内仅复制数据，不执行网络操作。 */
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static unsigned generation;
static int status;
static char qr[192], session[3072];
static bool running;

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
    qr[0] = 0;
    status = 0;
    portEXIT_CRITICAL(&lock);
}
void online_login_logout(void)
{
    online_login_cancel();
    portENTER_CRITICAL(&lock);
    memset(session, 0, sizeof(session));
    portEXIT_CRITICAL(&lock);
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
int online_login_status(char *url, size_t len)
{
    portENTER_CRITICAL(&lock);
    strlcpy(url, qr, len);
    int code = status;
    portEXIT_CRITICAL(&lock);
    return code;
}
static bool publish(unsigned gen, int code, const char *url, const char *cookie)
{
    portENTER_CRITICAL(&lock);
    bool active = gen == generation;
    if (active) {
        status = code;
        if (url) strlcpy(qr, url, sizeof(qr));
        if (cookie) strlcpy(session, cookie, sizeof(session));
    }
    portEXIT_CRITICAL(&lock);
    return active;
}
static void login_worker(void *arg)
{
    unsigned gen = (uintptr_t)arg;
    char key[128] = {0}, url[192];
    char *result = calloc(1, sizeof(session));
    int code = -1;
    if (!result) goto finish;
    for (int n=0; time(NULL)<1700000000 && n<15; ++n) {
        if (!publish(gen, 1, NULL, NULL)) goto finish;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    if (online_qr_request(NULL,key,sizeof(key)) != 801 || strspn(key,"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-") != strlen(key)) goto finish;
    snprintf(url,sizeof(url),"https://music.163.com/login?codekey=%s",key);
    code = 801;
    for (int i=0; i<75; i++) {
        if (!publish(gen,code,url,NULL)) goto finish;
        vTaskDelay(pdMS_TO_TICKS(2000));
        if (!publish(gen,code,NULL,NULL)) goto finish;
        code = online_qr_request(key,result,sizeof(session));
        if (code != 801 && code != 802) break;
    }
    if (code == 801 || code == 802) code = 800;
    if (code == 803 && (!strstr(result,"MUSIC_U=") || strpbrk(result,"\r\n"))) code = -1;
finish:
    publish(gen,code,NULL,code == 803 ? result : NULL);
    free(result);
    portENTER_CRITICAL(&lock);
    running = false;
    portEXIT_CRITICAL(&lock);
    wifi_mgr_release();
    vTaskDelete(NULL);
}
void online_login_start(void)
{
    portENTER_CRITICAL(&lock);
    if (running) {
        status = -2;
        portEXIT_CRITICAL(&lock);
        return;
    }
    running = true;
    unsigned gen = ++generation;
    status = 0;
    qr[0] = 0;
    portEXIT_CRITICAL(&lock);
    wifi_mgr_retain();
    if (xTaskCreate(login_worker,"qr_auth",10240,(void *)(uintptr_t)gen,3,NULL) != pdPASS) {
        wifi_mgr_release();
        portENTER_CRITICAL(&lock);
        running = false;
        status = -1;
        portEXIT_CRITICAL(&lock);
    }
}
