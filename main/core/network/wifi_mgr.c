/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * wifi_mgr.c -- WiFi STA 管理实现（esp_wifi + esp_netif）
 *
 * 扫描与连接由 LVGL 线程串行发起，驱动事件只更新状态。
 */

#include "core/network/wifi_mgr.h"
#include "core/network/wireless_mode.h"

#include <string.h>
#include <stdatomic.h>
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "lvgl.h"
#include "nvs.h"

#define WIFI_IDLE_MS 2500
#define WIFI_JOIN_MS 18000

static const char *TAG = "wifi";
typedef struct {
    char ssid[WIFI_MGR_SSID_MAX];
    char pass[WIFI_MGR_PASS_MAX];
} credentials_t;

static credentials_t saved;
static credentials_t candidate;
static esp_netif_t *netif;
static esp_event_handler_instance_t wifi_handler, ip_handler;
static lv_timer_t *monitor;
static uint32_t idle_since, join_started;
static atomic_uint users, time_generation;
static atomic_bool connected, connecting, scanning, clock_started;
static atomic_bool got_ip, disconnected;
static bool started, initialized, switching, save_failed;

void wifi_mgr_retain(void)
{
    atomic_fetch_add(&users, 1);
}

void wifi_mgr_release(void)
{
    atomic_fetch_sub(&users, 1);
}

static void load_saved(void)
{
    memset(&saved, 0, sizeof(saved));
    nvs_handle_t handle;
    if (nvs_open("wifi", NVS_READONLY, &handle) != ESP_OK) return;
    size_t size = sizeof(saved);
    if (nvs_get_blob(handle, "station", &saved, &size) != ESP_OK || size != sizeof(saved)) {
        memset(&saved, 0, sizeof(saved));
        size = sizeof(saved.ssid);
        if (nvs_get_str(handle, "ssid", saved.ssid, &size) == ESP_OK) {
            size = sizeof(saved.pass);
            if (nvs_get_str(handle, "pass", saved.pass, &size) != ESP_OK) saved.ssid[0] = 0;
        }
    }
    saved.ssid[sizeof(saved.ssid)-1] = 0;
    saved.pass[sizeof(saved.pass)-1] = 0;
    nvs_close(handle);
}

static esp_err_t save_verified(bool force)
{
    if (!force && !memcmp(&saved, &candidate, sizeof(saved))) return ESP_OK;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("wifi", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(handle, "station", &candidate, sizeof(candidate));
    if (err == ESP_OK) err = nvs_commit(handle);
    if (err == ESP_OK) {
        saved = candidate;
        nvs_erase_key(handle, "ssid");
        nvs_erase_key(handle, "pass");
        nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

esp_err_t wifi_mgr_flush_verified(void)
{
    // The IP event can arrive just before the LVGL network timer runs.
    if (!connected) {
        if (!got_ip || !connecting || switching) return ESP_OK;
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK || strcmp((char *)ap.ssid, candidate.ssid))
            return ESP_OK;
    }
    if (!candidate.ssid[0]) return ESP_OK;
    esp_err_t err = save_verified(true);
    save_failed = err != ESP_OK;
    return err;
}

bool wifi_mgr_has_credentials(void) { return saved.ssid[0] != 0; }
bool wifi_mgr_save_failed(void) { return save_failed; }
bool wifi_mgr_is_connected(void) { return connected; }
bool wifi_mgr_busy(void) { return connecting || scanning; }
uint32_t wifi_mgr_time_generation(void) { return atomic_load(&time_generation); }

bool wifi_mgr_get_ssid(char *buf, size_t len)
{
    if (!buf || !len || !connected) return false;
    strlcpy(buf, candidate.ssid, len);
    return true;
}

static void network_time_synced(struct timeval *value)
{
    if (value) atomic_fetch_add(&time_generation, 1);
}

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = data;
        if (event->esp_netif == netif) got_ip = true;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        wifi_event_sta_scan_done_t *event = data;
        ESP_LOGI(TAG, "scan done status=%u count=%u", (unsigned)event->status, (unsigned)event->number);
        scanning = false;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        connected = false;
        got_ip = false;
        disconnected = true;
    }
}

static esp_err_t start_join(void)
{
    wifi_config_t config = {0};
    memcpy(config.sta.ssid, candidate.ssid, strlen(candidate.ssid));
    memcpy(config.sta.password, candidate.pass, strlen(candidate.pass));
    config.sta.threshold.authmode = candidate.pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &config);
    if (err == ESP_OK && !started) {
        err = esp_wifi_start();
        started = err == ESP_OK;
    }
    if (err == ESP_OK) err = esp_wifi_connect();
    if (err != ESP_OK) connecting = false;
    return err;
}

static esp_err_t shutdown_wifi(void)
{
    esp_err_t err = ESP_OK;
    if (ip_handler) esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_handler);
    if (wifi_handler) esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_handler);
    ip_handler = wifi_handler = NULL;
    if (clock_started) esp_netif_sntp_deinit();
    clock_started = false;
    if (started) {
        if (scanning) esp_wifi_scan_stop();
        esp_wifi_clear_ap_list();
        esp_wifi_stop();
    }
    if (netif) esp_netif_destroy_default_wifi(netif);
    netif = NULL;
    if (initialized) {
        err = esp_wifi_deinit();
        ESP_LOGI(TAG, "Wi-Fi 释放: %s, internal=%u", esp_err_to_name(err),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    }
    initialized = started = switching = false;
    connected = connecting = scanning = false;
    disconnected = got_ip = false;
    memset(&candidate, 0, sizeof(candidate));
    memset(&saved, 0, sizeof(saved));
    if (monitor) lv_timer_delete(monitor);
    monitor = NULL;
    return err;
}

esp_err_t wifi_mgr_set_enabled(bool enabled)
{
    esp_err_t err = wireless_radio_set(WIRELESS_WIFI, enabled);
    if (err != ESP_OK || enabled) return err;
    return shutdown_wifi();
}

static void network_tick(lv_timer_t *timer)
{
    if (atomic_exchange(&disconnected, false)) {
        if (switching) {
            switching = false;
            start_join();
        } else {
            connecting = false;
            memset(&candidate, 0, sizeof(candidate));
        }
    }
    if (atomic_exchange(&got_ip, false) && connecting && !switching) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK && !strcmp((char *)ap.ssid, candidate.ssid)) {
            save_failed = save_verified(false) != ESP_OK;
            if (!clock_started) {
                esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.tencent.com");
                config.sync_cb = network_time_synced;
                clock_started = esp_netif_sntp_init(&config) == ESP_OK;
            } else {
                esp_netif_sntp_start();
            }
            connected = true;
            connecting = false;
            ESP_LOGI(TAG, "Wi-Fi 已获取 IP，NVS=%s", save_failed ? "failed" : "OK");
        }
    }
    if (connecting && lv_tick_elaps(join_started) >= WIFI_JOIN_MS) {
        switching = false;
        connecting = false;
        esp_wifi_disconnect();
    }
    if (atomic_load(&users) || connecting) idle_since = lv_tick_get();
    else if (lv_tick_elaps(idle_since) >= WIFI_IDLE_MS) shutdown_wifi();
}

static esp_err_t wifi_mgr_init(void)
{
    if (!wireless_radio_enabled(WIRELESS_WIFI)) return ESP_ERR_INVALID_STATE;
    idle_since = lv_tick_get();
    if (initialized) return ESP_OK;
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < 48 * 1024) return ESP_ERR_NO_MEM;
    monitor = lv_timer_create(network_tick, 150, NULL);
    if (!monitor) return ESP_ERR_NO_MEM;
    esp_netif_config_t sta_config = ESP_NETIF_DEFAULT_WIFI_STA();
    netif = esp_netif_new(&sta_config);
    if (!netif) {
        shutdown_wifi();
        return ESP_ERR_NO_MEM;
    }
    err = esp_netif_attach_wifi_station(netif);
    if (err == ESP_OK) err = esp_wifi_set_default_wifi_sta_handlers();
    if (err != ESP_OK) {
        shutdown_wifi();
        return err;
    }
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    bool high_capacity = !wireless_radio_enabled(WIRELESS_BT) &&
                         heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= 80 * 1024;
    int tx_limit = high_capacity ? 8 : 4;
    if (config.static_tx_buf_num > tx_limit) config.static_tx_buf_num = tx_limit;
    if (high_capacity) {
        config.static_rx_buf_num = 6;
        config.dynamic_rx_buf_num = 16;
    }
    if (config.mgmt_sbuf_num > 8) config.mgmt_sbuf_num = 8;
    if (config.cache_tx_buf_num > 16) config.cache_tx_buf_num = 16;
    config.nvs_enable = 0;
    err = esp_wifi_init(&config);
    initialized = err == ESP_OK;
    if (err == ESP_OK) err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL, &wifi_handler);
    if (err == ESP_OK) err = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, event_handler, NULL, &ip_handler);
    if (err != ESP_OK) {
        shutdown_wifi();
        return err;
    }
    esp_wifi_set_ps(wireless_radio_enabled(WIRELESS_BT) ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
    ESP_LOGI(TAG, "Wi-Fi 就绪, internal=%u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    return ESP_OK;
}

esp_err_t wifi_mgr_join(const char *ssid, const char *password)
{
    if (!wireless_radio_enabled(WIRELESS_WIFI)) return ESP_ERR_INVALID_STATE;
    if (!ssid || !*ssid || !password) return ESP_ERR_INVALID_ARG;
    if (strlen(ssid) >= sizeof(candidate.ssid) || strlen(password) >= sizeof(candidate.pass)) return ESP_ERR_INVALID_SIZE;
    if (!initialized || wifi_mgr_busy() || disconnected) return ESP_ERR_INVALID_STATE;
    credentials_t next = {0};
    strlcpy(next.ssid, ssid, sizeof(next.ssid));
    strlcpy(next.pass, password, sizeof(next.pass));
    if (connected && !memcmp(&candidate, &next, sizeof(next))) return ESP_OK;
    save_failed = false;
    connecting = true;
    join_started = lv_tick_get();
    if (connected) {
        switching = true;
        esp_err_t err = esp_wifi_disconnect();
        if (err == ESP_OK) {
            candidate = next;
            connected = false;
        } else {
            switching = connecting = false;
        }
        return err;
    }
    candidate = next;
    return start_join();
}

esp_err_t wifi_mgr_connect(void)
{
    if (!wireless_radio_enabled(WIRELESS_WIFI)) return ESP_ERR_INVALID_STATE;
    if (!initialized) {
        load_saved();
        if (!wifi_mgr_has_credentials()) return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = wifi_mgr_init();
    if (err != ESP_OK || connected || connecting) return err;
    if (!wifi_mgr_has_credentials()) return ESP_ERR_INVALID_STATE;
    return wifi_mgr_join(saved.ssid, saved.pass);
}

esp_err_t wifi_mgr_request_time(void)
{
    if (!connected) return wifi_mgr_connect();
    return clock_started ? esp_netif_sntp_start() : ESP_ERR_INVALID_STATE;
}

esp_err_t wifi_mgr_scan(void)
{
    if (!wireless_radio_enabled(WIRELESS_WIFI)) return ESP_ERR_INVALID_STATE;
    if (!initialized) load_saved();
    esp_err_t err = wifi_mgr_init();
    if (err != ESP_OK) return err;
    if (wifi_mgr_busy()) return ESP_ERR_INVALID_STATE;
    if (!started) {
        err = esp_wifi_start();
        if (err != ESP_OK) return err;
        started = true;
    }
    esp_wifi_clear_ap_list();
    scanning = true;
    err = esp_wifi_scan_start(NULL, false);
    if (err != ESP_OK) scanning = false;
    return err;
}
