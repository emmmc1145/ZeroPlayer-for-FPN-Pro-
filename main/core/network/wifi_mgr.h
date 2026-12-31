/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * wifi_mgr.h -- WiFi STA 管理（IDF 原生 esp_wifi，不走 Arduino）
 *
 * 参考工程 C:\Users\sunyu\Documents\ESP32S3-IDF_AMOLED_LVGL-V8 用 Arduino 的
 * `WiFi.h` 做同样的事，但它的 `online_net.cpp` 头注释里记了一条硬约束：
 * Arduino core 与 lwIP 的 `u32_t` / `ip4_addr` 在同一个编译单元里会撞车
 * （`lwip/ip4_addr.h:63: expected ')' before numeric constant`）。
 * 本工程是纯 IDF，直接用 esp_wifi + esp_netif，不存在这个问题，也就不需要
 * 把 WiFi 和 HTTP 拆成两个编译单元。
 *
 * ## 为什么单独一个模块
 *
 * 在线音乐要用网，但"配网/连接/查状态"不是在线音乐的一部分，而是它依赖的
 * 基础能力：菜单页要显示 WiFi 状态、断网要能提示重连。所以单独拎出来。
 *
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** SSID 协议上限 32 字节 + 结尾 '\0' */
#define WIFI_MGR_SSID_MAX 33
/** WPA2 密码上限 64 字节 + 结尾 '\0' */
#define WIFI_MGR_PASS_MAX 65

esp_err_t wifi_mgr_set_enabled(bool enabled);
void wifi_mgr_retain(void);
void wifi_mgr_release(void);
bool wifi_mgr_has_credentials(void);
bool wifi_mgr_get_ssid(char *buf, size_t buf_len);
esp_err_t wifi_mgr_join(const char *ssid, const char *password);
bool wifi_mgr_save_failed(void);
esp_err_t wifi_mgr_flush_verified(void);
esp_err_t wifi_mgr_connect(void);
esp_err_t wifi_mgr_scan(void);
bool wifi_mgr_busy(void);
esp_err_t wifi_mgr_request_time(void);
uint32_t wifi_mgr_time_generation(void);
bool wifi_mgr_is_connected(void);

#ifdef __cplusplus
}
#endif
