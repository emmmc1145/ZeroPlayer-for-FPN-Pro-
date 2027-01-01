/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * online_api.c -- 在线音乐接口实现（esp_http_client + 自写的极简 JSON 取值）
 *
 * 为什么不用 cJSON：IDF 6.1 已经把树里的 `json` 组件移走了，要用得从组件仓库拉
 * `espressif/cjson`；而我们只需要从固定形状的应答里抠三个字段（歌名/歌手/直链），
 * 加一个外部依赖不值得。这里做的是**针对性的取值**，不是通用解析器：
 *
 *   - 找 `"key"` → 冒号 → 值（字符串按 JSON 转义规则反转义，含 \uXXXX → UTF-8）；
 *   - 搜歌遍历 `"songs": [ ... ]`，按 `{}` 配对切出每个对象。
 *
 * 服务端换了字段名会解析失败，但日志会把响应前 120 字节打出来，改起来是分钟级的事。
 */

#include "core/network/online_api.h"
#include "core/network/wifi_mgr.h"
#include "lwip/netdb.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdatomic.h>
#include "esp_timer.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_crt_bundle.h"
#include "core/network/online_login.h"
#include "esp_log.h"

static const char *TAG = "online";

#define ONLINE_API_BASE  "https://" ONLINE_API_HOST
#define ONLINE_API_LEVEL "exhigh"

/**
 * realIP：服务端部署在境外机房，网易云按请求来源 IP 判区域版权，
 * 不带这个参数时几乎每首都是 "亲爱的,暂无版权"（实测 36 首只放出 5 首）。
 * 带上一个国内 IPv4 后，同一批曲目 16/16 都能拿到直链（VIP 曲目降到 128k）。
 * 这是调接口时必须补的参数，换成别的国内 IP 同样有效。
 */
#define ONLINE_API_REAL_IP "116.25.146.177"

/** 搜索响应可能 20~40KB，给足一点；超过就截断（JSON 不完整会解析失败，日志能看出来） */
#define ONLINE_BODY_MAX (48 * 1024)
/** 单次下载超时（一首 320k 的歌约 8MB，慢的时候要几十秒） */
#define ONLINE_DL_TIMEOUT_MS 10000L
/** 普通接口超时 */
#define ONLINE_REQ_TIMEOUT_MS 20000

/* ================================================================ 工具 */

/** URL 百分号编码（保留 unreserved，其余按 UTF-8 字节转 %XX） */
static void url_encode(const char *in, char *out, size_t out_len)
{
    static const char *hex = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p != '\0' && o + 4 < out_len; p++) {
        unsigned char c = *p;
        bool keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                    c == '-' || c == '_' || c == '.' || c == '~';
        if (keep) {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 0x0F];
        }
    }
    out[o] = '\0';
}

/** PSRAM 优先的分配（响应体/下载缓冲都是"用完就还"的大块） */
static void *psram_alloc(size_t bytes)
{
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return (p != NULL) ? p : malloc(bytes);
}

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    bool overflow;
    int read_timeout;
    char *auth;
    size_t auth_size;
} http_body_t;

// Keep only the login pair, never Set-Cookie attributes or analytics cookies.
static bool extract_auth(const char *s, char *out, size_t cap)
{
    if (!out || !s) return false;
    const char *p=s;
    while ((p=strstr(p,"MUSIC_U="))) {
        if (p==s || strchr(" ;,\\\"",p[-1])) {
            size_t n=strcspn(p,";, \n\r\t\\\"");
            if (n>8 && n<cap && strncmp(p+8,"deleted",7)) {
                memcpy(out,p,n);
                out[n]=0;
                return true;
            }
        }
        p+=8;
    }
    return false;
}

static esp_err_t http_event_cb(esp_http_client_event_t *evt)
{
    if (evt->event_id==HTTP_EVENT_ON_HEADER && evt->header_key &&
        !strcasecmp(evt->header_key,"Set-Cookie")) {
        http_body_t *b=evt->user_data;
        if (b && b->auth) extract_auth(evt->header_value,b->auth,b->auth_size);
    }
    if (evt->event_id == HTTP_EVENT_ON_CONNECTED) {
        ESP_LOGI(TAG, "HTTPS connected");
        esp_http_client_set_timeout_ms(evt->client, ((http_body_t *)evt->user_data)->read_timeout);
        return ESP_OK;
    }
    http_body_t *body = (http_body_t *)evt->user_data;
    if (evt->event_id != HTTP_EVENT_ON_DATA || body == NULL || body->buf == NULL ||
        evt->data == NULL || evt->data_len <= 0) {
        return ESP_OK;
    }
    if (body->len + (size_t)evt->data_len >= body->cap) {
        body->overflow = true;
        return ESP_OK;
    }
    memcpy(body->buf + body->len, evt->data, (size_t)evt->data_len);
    body->len += (size_t)evt->data_len;
    body->buf[body->len] = '\0';
    return ESP_OK;
}

/**
 * @brief GET 一个 URL，把响应体读进 out（'\0' 结尾，调用方 free）
 *
 * 仅访问固定 HTTPS API，校验证书链与主机名，不跟随重定向。
 *
 * 每次请求**新建** client。曾试过复用同一 handle 开 keep-alive 省握手
 * （一次握手 ≈ 7 秒，连续几个请求很划算），但实测第三个请求起连接已死，
 * 复用手柄会卡住甚至重启；稳定性优先，退回一次一连接。
 */
static esp_err_t request_node(const char *route, const char *address, char **out_body, char *auth, size_t size)
{
    http_body_t body = {.auth=auth,.auth_size=size};
    if (auth) auth[0]=0;
    bool qr = strncmp(route,"/login/qr/",10)==0;
    body.read_timeout = qr ? 30000 : 15000;
    body.cap = ONLINE_BODY_MAX;
    body.buf = psram_alloc(body.cap);
    if (body.buf == NULL) {
        ESP_LOGE(TAG, "响应缓冲分配失败（%d 字节）", ONLINE_BODY_MAX);
        return ESP_ERR_NO_MEM;
    }
    body.buf[0] = '\0';

    esp_http_client_config_t cfg = {
        .host = address,
        .port = 443,
        .path = route,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .common_name = ONLINE_API_HOST,
        .method = HTTP_METHOD_GET,
        .timeout_ms = qr ? 30000 : ONLINE_REQ_TIMEOUT_MS,
        .addr_type = HTTP_ADDR_TYPE_INET,
        .buffer_size = 4096,
        .buffer_size_tx = 4096,
        .user_agent = "ESP32-S31/1.0",
        .disable_auto_redirect = true,
        .event_handler = http_event_cb,
        .user_data = &body,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .skip_cert_common_name_check = false, /* 关掉它：置 true 会连 SNI 一起不发，CDN 直接回 handshake_failure(-0x7780) */
        .keep_alive_enable = false,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        free(body.buf);
        return ESP_FAIL;
    }

    esp_err_t err = esp_http_client_set_header(client, "Host", ONLINE_API_HOST);
    if (err == ESP_OK) err = online_login_attach(client);
    if (err == ESP_OK) err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%.*s 请求失败：%s", (int)strcspn(route, "?"), route, esp_err_to_name(err));
        free(body.buf);
        return err;
    }
    if (status < 200 || status >= 300) {
        ESP_LOGW(TAG, "HTTP %d", status);
        free(body.buf);
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (body.overflow) {
        ESP_LOGW(TAG, "响应体超过 %d 字节被截断", ONLINE_BODY_MAX);
        free(body.buf);
        return ESP_ERR_INVALID_SIZE;
    }

    *out_body = body.buf;
    return ESP_OK;
}

static bool retryable(esp_err_t err)
{
    return err == ESP_ERR_HTTP_CONNECT || err == ESP_ERR_HTTP_CONNECTION_CLOSED ||
        err == ESP_ERR_HTTP_FETCH_HEADER || err == ESP_ERR_HTTP_READ_TIMEOUT ||
        err == ESP_ERR_HTTP_EAGAIN || err == ESP_ERR_HTTP_INCOMPLETE_DATA || err == ESP_ERR_TIMEOUT;
}

static bool node_reachable(struct in_addr ip)
{
    struct sockaddr_in endpoint = {.sin_family = AF_INET, .sin_port = htons(443), .sin_addr = ip};
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return false;
    bool ready = false;
    if (fcntl(fd, F_SETFL, O_NONBLOCK) == 0) {
        int result = connect(fd, (struct sockaddr *)&endpoint, sizeof(endpoint));
        ready = result == 0;
        if (!ready && errno == EINPROGRESS) {
            fd_set writable;
            FD_ZERO(&writable);
            FD_SET(fd, &writable);
            struct timeval wait = {.tv_usec = 750000};
            int error = 0;
            socklen_t size = sizeof(error);
            ready = select(fd + 1, NULL, &writable, NULL, &wait) > 0 &&
                    getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && !error;
        }
    }
    close(fd);
    return ready;
}

static esp_err_t http_get_auth(const char *url, char **body, char *auth, size_t size)
{
    static atomic_uint preferred;
    const char *route = url + strlen(ONLINE_API_BASE);
    for (int wait = 0; time(NULL) < 1700000000 && wait < 15; ++wait) {
        if (!wifi_mgr_is_connected()) return ESP_ERR_INVALID_STATE;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    if (time(NULL) < 1700000000) return ESP_ERR_TIMEOUT;
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *list = NULL;
    struct in_addr nodes[CONFIG_LWIP_DNS_MAX_HOST_IP];
    unsigned count = 0;
    unsigned last = atomic_load(&preferred);
    for (int attempt = 0; attempt < 2 && !count; ++attempt) {
        if (!wifi_mgr_is_connected()) return ESP_ERR_INVALID_STATE;
        if (attempt) vTaskDelay(pdMS_TO_TICKS(300));
        if (getaddrinfo(ONLINE_API_HOST, NULL, &hints, &list) != 0) continue;
        for (struct addrinfo *entry = list; entry && count < CONFIG_LWIP_DNS_MAX_HOST_IP; entry = entry->ai_next) {
            struct in_addr ip = ((struct sockaddr_in *)entry->ai_addr)->sin_addr;
            unsigned index = 0;
            while (index < count && nodes[index].s_addr != ip.s_addr) ++index;
            if (index < count || !ip.s_addr) continue;
            if (count && ip.s_addr == last) {
                nodes[count++] = nodes[0];
                nodes[0] = ip;
            } else nodes[count++] = ip;
        }
        freeaddrinfo(list);
    }
    if (!count) {
        ESP_LOGW(TAG, "API DNS resolution failed");
        return ESP_ERR_HTTP_CONNECT;
    }
    esp_err_t err = ESP_ERR_HTTP_CONNECT;
    int64_t start = esp_timer_get_time();
    unsigned attempts = count == 1 ? 2 : count;
    bool tried = false;
    for (unsigned attempt = 0; attempt < attempts; ++attempt) {
        if (!wifi_mgr_is_connected()) return ESP_ERR_INVALID_STATE;
        if (tried && esp_timer_get_time() - start >= 30000000) break;
        if (attempt && count == 1) vTaskDelay(pdMS_TO_TICKS(300));
        struct in_addr ip = nodes[attempt % count];
        if (count > 1 && ip.s_addr != last && !node_reachable(ip) && (tried || attempt + 1 < count)) continue;
        char address[INET_ADDRSTRLEN];
        if (!inet_ntop(AF_INET, &ip, address, sizeof(address))) continue;
        ESP_LOGI(TAG, "HTTPS node %u/%u %s", attempt + 1, attempts, address);
        tried = true;
        err = request_node(route, address, body, auth, size);
        if (err == ESP_OK) atomic_store(&preferred, ip.s_addr);
        if (!retryable(err) || !strncmp(route,"/login/qr/",10)) break;
        if (ip.s_addr == last) atomic_store(&preferred, 0);
    }
    return err;
}

/* ---------------------------------------------------------------- 极简 JSON */

/** 跳过空白 */
static esp_err_t http_get(const char *url, char **body)
{
    return http_get_auth(url,body,NULL,0);
}

static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    return p;
}

/** 在 [from, end) 里找 `"key"`，返回其冒号后的值起点；找不到返回 NULL */
static const char *find_key(const char *from, const char *end, const char *key)
{
    size_t klen = strlen(key);
    for (const char *p = from; p != NULL && p + klen + 2 < end; p++) {
        if (*p != '"') {
            continue;
        }
        if (memcmp(p + 1, key, klen) == 0 && p[1 + klen] == '"') {
            const char *q = skip_ws(p + 2 + klen);
            if (*q == ':') {
                return skip_ws(q + 1);
            }
        }
    }
    return NULL;
}

/**
 * @brief 在对象内部只看"第一层"的键
 *
 * 歌单条目长这样：{"album":{"artist":{"id":0,...},"id":123},"id":456,...}
 * 直接 find_key(obj,"id") 会先撞到 album.artist.id（值 0），于是整首被丢掉。
 * 这里用花括号/方括号深度计数跳过嵌套，只匹配 depth==1 处的键。
 *
 * @param obj 对象起始的 '{'
 * @param end 整个 JSON 的结尾
 */
static const char *find_key_own(const char *obj, const char *end, const char *key)
{
    size_t klen = strlen(key);
    int depth = 0;
    bool in_str = false;
    for (const char *p = obj; p < end; p++) {
        char c = *p;
        if (in_str) {
            if (c == '\\' && p + 1 < end) {
                p++;
            } else if (c == '"') {
                in_str = false;
            }
            continue;
        }
        if (c == '"') {
            /* 深度为 1 时的字符串才是本对象的键 */
            if (depth == 1 && p + klen + 2 < end && memcmp(p + 1, key, klen) == 0 &&
                p[1 + klen] == '"') {
                const char *q = skip_ws(p + 2 + klen);
                if (q < end && *q == ':') {
                    return skip_ws(q + 1);
                }
            }
            in_str = true;
            continue;
        }
        if (c == '{' || c == '[') {
            depth++;
        } else if (c == '}' || c == ']') {
            depth--;
            if (depth <= 0) {
                return NULL;
            }
        }
    }
    return NULL;
}

/** 先按"本层键"找，找不到再退回全对象搜索（兼容旧格式） */
static const char *find_key_best(const char *obj, const char *end, const char *key)
{
    const char *v = find_key_own(obj, end, key);
    return v != NULL ? v : find_key(obj, end, key);
}

/** 把 UTF-8 码点写进 out（\uXXXX 用） */
static size_t utf8_put(char *out, size_t o, size_t out_len, unsigned cp)
{
    if (cp < 0x80) {
        if (o + 1 < out_len) {
            out[o++] = (char)cp;
        }
    } else if (cp < 0x800) {
        if (o + 2 < out_len) {
            out[o++] = (char)(0xC0 | (cp >> 6));
            out[o++] = (char)(0x80 | (cp & 0x3F));
        }
    } else if (cp < 0x10000) {
        if (o + 3 < out_len) {
            out[o++] = (char)(0xE0 | (cp >> 12));
            out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (cp & 0x3F));
        }
    } else {
        if (o + 4 < out_len) {
            out[o++] = (char)(0xF0 | (cp >> 18));
            out[o++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    return o;
}

/**
 * @brief 从 p（指向 `"`）解析一个 JSON 字符串到 out，返回字符串后的位置
 *
 * 处理 \" \\ \/ \b \f \n \r \t \uXXXX；遇到未加引号或截断返回 NULL。
 */
static const char *parse_string(const char *p, char *out, size_t out_len)
{
    if (p == NULL || *p != '"') {
        return NULL;
    }
    p++;
    size_t o = 0;
    while (*p != '\0' && *p != '"') {
        char c = *p++;
        if (c == '\\' && *p != '\0') {
            char e = *p++;
            switch (e) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'u': {
                unsigned cp = 0;
                for (int i = 0; i < 4; i++) {
                    char h = *p++;
                    unsigned v;
                    if (h >= '0' && h <= '9') {
                        v = (unsigned)(h - '0');
                    } else if (h >= 'a' && h <= 'f') {
                        v = (unsigned)(h - 'a' + 10);
                    } else if (h >= 'A' && h <= 'F') {
                        v = (unsigned)(h - 'A' + 10);
                    } else {
                        return NULL;
                    }
                    cp = (cp << 4) | v;
                }
                /* 代理对：\uD8xx 后面紧跟 \uDCxx */
                if (cp >= 0xD800 && cp <= 0xDBFF && p[0] == '\\' && p[1] == 'u') {
                    p += 2;
                    unsigned lo = 0;
                    for (int i = 0; i < 4; i++) {
                        char h = *p++;
                        unsigned v;
                        if (h >= '0' && h <= '9') {
                            v = (unsigned)(h - '0');
                        } else if (h >= 'a' && h <= 'f') {
                            v = (unsigned)(h - 'a' + 10);
                        } else if (h >= 'A' && h <= 'F') {
                            v = (unsigned)(h - 'A' + 10);
                        } else {
                            return NULL;
                        }
                        lo = (lo << 4) | v;
                    }
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                }
                o = utf8_put(out, o, out_len, cp);
                continue;
            }
            default: c = e; break; /* \" \\ \/ */
            }
        }
        if (o + 1 < out_len) {
            out[o++] = c;
        }
    }
    if (*p != '"') {
        return NULL;
    }
    if (out != NULL && out_len > 0) {
        out[o] = '\0';
    }
    return p + 1;
}

/** 取对象里的字符串字段；不存在返回 false */
static bool json_str(const char *obj, const char *end, const char *key, char *out, size_t out_len)
{
    const char *v = find_key(obj, end, key);
    return v != NULL && parse_string(v, out, out_len) != NULL;
}

/**
 * @brief 只在本层找的字符串取值（song 对象里有 album.name / artists[].name 干扰）
 */
static bool json_str_own(const char *obj, const char *end, const char *key, char *out, size_t out_len)
{
    const char *v = find_key_own(obj, end, key);
    return v != NULL && parse_string(v, out, out_len) != NULL;
}

/** 只在本层找的整数取值 */
static int64_t json_int_own(const char *obj, const char *end, const char *key)
{
    const char *v = find_key_own(obj, end, key);
    if (v == NULL) {
        return 0;
    }
    if (*v == '"') {
        char tmp[32];
        if (parse_string(v, tmp, sizeof(tmp)) == NULL) {
            return 0;
        }
        return strtoll(tmp, NULL, 10);
    }
    return strtoll(v, NULL, 10);
}

/** 取对象里的整数字段（也可能是字符串形式的数字） */
static int64_t json_int(const char *obj, const char *end, const char *key)
{
    const char *v = find_key(obj, end, key);
    if (v == NULL) {
        return 0;
    }
    if (*v == '"') {
        char tmp[32];
        if (parse_string(v, tmp, sizeof(tmp)) == NULL) {
            return 0;
        }
        return strtoll(tmp, NULL, 10);
    }
    return strtoll(v, NULL, 10);
}

void online_account_info(char *out, size_t len, bool fallback)
{
    char url[160], *json=NULL;
    snprintf(url,sizeof(url),ONLINE_API_BASE "/%s?timestamp=%lld",fallback ? "login/status" : "user/account",(long long)time(NULL)*1000);
    if (http_get(url,&json)!=ESP_OK) return;
    const char *end=json+strlen(json);
    const char *profile=find_key(json,end,"profile");
    ESP_LOGI(TAG,"Account query %d: code=%d profile=%d",fallback,(int)json_int(json,end,"code"),profile && *profile=='{');
    if (profile && *profile=='{') {
        char nickname[96]={0};
        json_str_own(profile,end,"nickname",nickname,sizeof(nickname));
        long long id=json_int_own(profile,end,"userId");
        if (id>0) snprintf(out,len,"%s\nUID %lld",nickname,id);
        else strlcpy(out,nickname,len);
    }
    free(json);
}

int online_qr_request(const char *key, char *out, size_t len)
{
    char url[320], *json = NULL;
    long long stamp = (long long)time(NULL)*1000 + esp_timer_get_time()/1000%1000;
    if (key) snprintf(url, sizeof(url), ONLINE_API_BASE "/login/qr/check?key=%s&timestamp=%lld", key, stamp);
    else snprintf(url, sizeof(url), ONLINE_API_BASE "/login/qr/key?timestamp=%lld", stamp);
    if (http_get_auth(url, &json, key ? out : NULL, len) != ESP_OK) return -1;
    const char *end = json + strlen(json);
    int code = key ? (int)json_int_own(json,end,"code") : 801;
    if (!key && (!json_str(json,end,"unikey",out,len) || !out[0] || strlen(out)>=len-1)) code=-1;
    if (key && code==803) {
        bool header=out[0]!=0;
        const char *value=find_key(json,end,"cookie");
        char *decoded=psram_alloc(strlen(json)+1);
        if (decoded && value && parse_string(value,decoded,strlen(json)+1))
            extract_auth(decoded,out,len);
        free(decoded);
        if (!out[0]) code=-4;
        ESP_LOGI(TAG,"QR authorization: header=%d body_field=%d session=%d",header,value!=NULL,out[0]!=0);
    }
    free(json);
    return code;
}

/* ================================================================ 搜歌 */

#ifndef ONLINE_ARTIST_LEN
#define ONLINE_ARTIST_LEN 96
#endif

esp_err_t online_api_search(const char *keywords, online_track_t *out, int max, int *count)
{
    if (keywords == NULL || out == NULL || count == NULL || max <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    *count = 0;
    if (max > ONLINE_MAX_RESULTS) {
        max = ONLINE_MAX_RESULTS;
    }

    char enc[256];
    url_encode(keywords, enc, sizeof(enc));

    static char url[512];
    snprintf(url, sizeof(url), ONLINE_API_BASE "/search?keywords=%s&limit=%d&type=1", enc, max);

    char *json = NULL;
    esp_err_t err = http_get(url, &json);
    if (err != ESP_OK) {
        return err;
    }

    const char *end = json + strlen(json);

    ESP_LOGI(TAG, "搜索响应 %d 字节", (int)(end - json));

    /* 结果在 result.songs[]；也有接口直接给 songs[] */
    const char *songs = find_key(json, end, "songs");
    if (songs == NULL || *songs != '[') {
        ESP_LOGW(TAG, "搜索响应里没有 songs 数组（前 120 字节：%.120s）", json);
        free(json);
        return ESP_ERR_INVALID_RESPONSE;
    }

    int n = 0;
    const char *p = songs + 1;
    while (p < end && *p != ']' && n < max) {
        /* 找下一个对象的 '{' */
        while (p < end && *p != '{' && *p != ']') {
            p++;
        }
        if (p >= end || *p != '{') {
            break;
        }
        /* 花括号配对（字符串内的 {} 不算） */
        const char *obj = p;
        int depth = 0;
        bool in_str = false;
        const char *q = p;
        for (; q < end; q++) {
            char c = *q;
            if (in_str) {
                if (c == '\\' && q + 1 < end) {
                    q++;
                } else if (c == '"') {
                    in_str = false;
                }
                continue;
            }
            if (c == '"') {
                in_str = true;
            } else if (c == '{') {
                depth++;
            } else if (c == '}') {
                depth--;
                if (depth == 0) {
                    q++;
                    break;
                }
            }
        }
        if (depth != 0) {
            break;
        }

        online_track_t *t = &out[n];
        memset(t, 0, sizeof(*t));
        t->id = json_int_own(obj, q, "id");          /* 本层 id，别撞 album.artist.id */
        json_str_own(obj, q, "name", t->name, sizeof(t->name));
        ESP_LOGD(TAG, "第 %d 首：id=%lld name=%s", n, (long long)t->id, t->name);

        /* 歌手：ar[] 里每个对象的 name；拿不到就看艺术家字段 */
        const char *ar = find_key_best(obj, q, "ar");
        if (ar == NULL) {
            ar = find_key(obj, q, "artists");
        }
        if (ar != NULL && *ar == '[') {
            const char *ap = ar;
            size_t used = 0;
            while (ap < q && *ap != ']') {
                while (ap < q && *ap != '{' && *ap != ']') {
                    ap++;
                }
                if (ap >= q || *ap != '{') {
                    break;
                }
                char one[ONLINE_ARTIST_LEN];
                if (json_str_own(ap, q, "name", one, sizeof(one)) && one[0] != '\0') {
                    if (used > 0 && used + 1 < sizeof(t->artist)) {
                        t->artist[used++] = '/';
                    }
                    size_t len = strlen(one);
                    size_t room = sizeof(t->artist) - 1 - used;
                    if (len > room) {
                        len = room;
                    }
                    memcpy(t->artist + used, one, len);
                    used += len;
                    t->artist[used] = '\0';
                }
                ap++;
            }
        }

        /* 专辑：al.name */
        const char *al = find_key_best(obj, q, "al");
        if (al == NULL) {
            al = find_key_best(obj, q, "album");   /* 老格式用 album */
        }
        if (al != NULL && *al == '{') {
            json_str_own(al, q, "name", t->album, sizeof(t->album));
        }
        t->duration_ms = (int)json_int_own(obj, q, "dt");
        if (t->duration_ms == 0) {
            t->duration_ms = (int)json_int_own(obj, q, "duration");   /* 老格式 */
        }

        if (t->id != 0) {
            if (t->name[0] == '\0') {
                snprintf(t->name, sizeof(t->name), "曲目 %lld", (long long)t->id);
            }
            n++;
        }
        p = q;
    }

    free(json);
    *count = n;
    ESP_LOGI(TAG, "搜索「%s」拿到 %d 首", keywords, n);
    return ESP_OK;
}

/* ================================================================ 直链 */

esp_err_t online_api_get_url(int64_t id, char *url, size_t url_len)
{
    if (id == 0 || url == NULL || url_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    url[0] = '\0';

    /**
     * 音质逐级降级。
     * 必须带 realIP：服务端在境外，不带的话网易云按来源 IP 判"无版权"，
     * 实测同一批曲目从 5/36 变成 16/16（VIP 曲目自动降到 128k，也能听）。
     * 另外 exhigh（320k）对会员曲目仍会给 null，所以保留降级链。
     */
    static const char *k_levels[] = {ONLINE_API_LEVEL, "higher", "standard"};

    for (size_t i = 0; i < sizeof(k_levels) / sizeof(k_levels[0]); i++) {
        static char req[384];
        snprintf(req, sizeof(req), ONLINE_API_BASE "/song/url/v1?id=%lld&level=%s&realIP=%s",
                 (long long)id, k_levels[i], ONLINE_API_REAL_IP);

        char *json = NULL;
        esp_err_t err = http_get(req, &json);
        if (err != ESP_OK) return err;

        const char *end = json + strlen(json);
        const char *data = find_key(json, end, "data");
        if (!data || *data != '[' || json_int_own(json, end, "code") != 200) {
            ESP_LOGW(TAG, "播放地址接口响应异常，code=%lld", (long long)json_int_own(json, end, "code"));
            free(json);
            return ESP_ERR_INVALID_RESPONSE;
        }
        const char *scan_from = data;

        /* data[0].url：data 里第一个 url 字段就是第一首的 */
        bool got = false;
        const char *u = find_key(scan_from, end, "url");
        if (u != NULL && *u == '"') {
            if (parse_string(u, url, url_len) != NULL && url[0] != '\0') {
                got = true;
            }
        }
        if (!got) {
            int64_t code = json_int(json, end, "code");
            ESP_LOGW(TAG, "歌曲 %lld 的 %s 直链不可用（code=%d），降一档再试",
                     (long long)id, k_levels[i], (int)code);
        }
        free(json);
        if (got) {
            if (i > 0) {
                ESP_LOGI(TAG, "歌曲 %lld 降到 %s 才拿到直链", (long long)id, k_levels[i]);
            }
            return ESP_OK;
        }
    }

    ESP_LOGW(TAG, "歌曲 %lld 三档音质都拿不到直链（无版权或需会员）", (long long)id);
    return ESP_ERR_NOT_FOUND;
}

/* ================================================================ 版权检查 */

esp_err_t online_api_check_music(int64_t id, bool *available)
{
    if (id == 0 || available == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *available = true; /* 网络挂了就当"可能可播"，别冤枉人家 */

    static char req[256];
    snprintf(req, sizeof(req), ONLINE_API_BASE "/check/music?id=%lld&realIP=%s",
             (long long)id, ONLINE_API_REAL_IP);

    char *json = NULL;
    esp_err_t err = http_get(req, &json);
    if (err != ESP_OK) {
        return err;
    }

    /* 只看 "success":true/false —— 应答很短，不值得走完整解析 */
    const char *end = json + strlen(json);
    const char *s = find_key(json, end, "success");
    if (s != NULL) {
        *available = (strncmp(s, "true", 4) == 0);
    }
    if (!*available) {
        ESP_LOGI(TAG, "歌曲 %lld 暂无版权（服务端: %.80s）", (long long)id, json);
    }
    free(json);
    return ESP_OK;
}

/* ================================================================ 歌词 */

esp_err_t online_api_get_lyric(int64_t id, char *lyric, size_t lyric_len)
{
    if (id == 0 || lyric == NULL || lyric_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    lyric[0] = '\0';

    static char req[320];
    snprintf(req, sizeof(req), ONLINE_API_BASE "/lyric?id=%lld", (long long)id);

    char *json = NULL;
    esp_err_t err = http_get(req, &json);
    if (err != ESP_OK) {
        return err;
    }

    const char *end = json + strlen(json);
    /* 应答形状：{"lrc":{"version":..,"lyric":"[00:00.00]..."}, "tlyric":{...}}
       先定位 "lrc" 对象，再在它里面取 lyric 字段 */
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    const char *lrc = find_key(json, end, "lrc");
    if (lrc != NULL && *lrc == '{') {
        if (json_str_own(lrc, end, "lyric", lyric, lyric_len) && lyric[0] != '\0') {
            ret = ESP_OK;
        }
    }

    free(json);
    return ret;
}

/* ================================================================ 封面 */

esp_err_t online_api_get_pic_url(int64_t id, char *url, size_t url_len)
{
    if (id == 0 || url == NULL || url_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    url[0] = '\0';

    static char req[320];
    snprintf(req, sizeof(req), ONLINE_API_BASE "/song/detail?ids=%lld", (long long)id);

    char *json = NULL;
    esp_err_t err = http_get(req, &json);
    if (err != ESP_OK) {
        return err;
    }

    const char *end = json + strlen(json);
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    char pic[384];
    const char *songs = find_key(json, end, "songs");
    const char *album = songs ? find_key(songs, end, "al") : NULL;
    if (!album && songs) album = find_key(songs, end, "album");
    if (album && json_str_own(album, end, "picUrl", pic, sizeof(pic))) {
        const char *host = !strncmp(pic,"https://",8) ? pic+8 : !strncmp(pic,"http://",7) ? pic+7 : NULL;
        if (host && *host) {
            int n = snprintf(url,url_len,"https://%s%cparam=460y460",host,strchr(host,'?') ? '&' : '?');
            if (n>0 && (size_t)n<url_len) ret = ESP_OK;
        }
    }

    free(json);
    return ret;
}

/* ================================================================ 下载 */

esp_err_t online_api_download(const char *url, const char *path, size_t *bytes_out)
{
    if (url == NULL || path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (bytes_out != NULL) {
        *bytes_out = 0;
    }

    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        ESP_LOGE(TAG, "打不开目标文件：%s", path);
        return ESP_FAIL;
    }

    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = ONLINE_DL_TIMEOUT_MS,
        .addr_type = HTTP_ADDR_TYPE_INET,
        .user_agent = "ESP32-S31/1.0",
        .buffer_size = 4096,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .skip_cert_common_name_check = false, /* 关掉它：置 true 会连 SNI 一起不发，CDN 直接回 handshake_failure(-0x7780) */
        .keep_alive_enable = false,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        fclose(f);
        return ESP_FAIL;
    }

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "连接下载地址失败：%s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        fclose(f);
        remove(path);
        return err;
    }

    int64_t content_len = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) {
        ESP_LOGW(TAG, "下载返回 HTTP %d", status);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        fclose(f);
        remove(path);
        return ESP_ERR_INVALID_RESPONSE;
    }

    /* 收数据的临时缓冲走 PSRAM：内部 RAM 要留给 WiFi 和刷屏 */
    const size_t chunk = 16 * 1024;
    char *buf = (char *)psram_alloc(chunk);
    if (buf == NULL) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        fclose(f);
        remove(path);
        return ESP_ERR_NO_MEM;
    }

    size_t written = 0;
    while (true) {
        int r = esp_http_client_read(client, buf, (int)chunk);
        if (r < 0) {
            ESP_LOGW(TAG, "读取下载数据出错（已写 %u 字节）", (unsigned)written);
            err = ESP_FAIL;
            break;
        }
        if (r == 0) {
            break;
        }
        if (fwrite(buf, 1, (size_t)r, f) != (size_t)r) {
            ESP_LOGW(TAG, "写卡失败（已写 %u 字节，卡满？）", (unsigned)written);
            err = ESP_FAIL;
            break;
        }
        written += (size_t)r;
    }

    free(buf);
    if (!esp_http_client_is_complete_data_received(client)) err = ESP_ERR_INVALID_SIZE;
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (fclose(f) != 0) err = ESP_FAIL;

    if (err != ESP_OK || written == 0) {
        remove(path);
        return (err != ESP_OK) ? err : ESP_FAIL;
    }
    if (content_len > 0 && (size_t)content_len != written) {
        ESP_LOGW(TAG, "下载长度不符：期望 %lld，实际 %u", (long long)content_len, (unsigned)written);
    }

    if (bytes_out != NULL) {
        *bytes_out = written;
    }
    ESP_LOGI(TAG, "已下载 %u 字节 → %s", (unsigned)written, path);
    return ESP_OK;
}
