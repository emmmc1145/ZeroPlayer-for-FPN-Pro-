/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * online_ui.c -- 在线音乐页
 *
 * 界面照本地列表页的样式（纯黑底、圆角卡片、页签栏下面一条强调色分隔线），
 * 但数据来自 `core/network/online_api.c`，播放优先用本地缓存，否则走环形缓冲。
 *
 * 单请求单响应。后台只写工作缓冲；LVGL 收到完成通知后才读结果。
 * 退出页面时递增代次，旧请求不能在新页面触发起播。
 */

#include "ui/online_ui.h"
#include "ui/wifi_ui.h"
#include "ui/login_ui.h"
#include "ui/music_palette.h"
#include "core/network/online_login.h"
#include "ui/font_menu_30.h"
#include <stdatomic.h>

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "src/extra/libs/png/lodepng.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include "core/music/music_player.h"
#include "core/music/lyrics.h"
#include "core/music/cover_art.h"
#include "core/network/online_api.h"
#include "core/network/online_stream.h"
#include "core/network/wifi_mgr.h"
#include "core/ui/font_ttf.h"
#include "core/ui/lvgl_port.h"
#include "ui/player_ui.h"

static const char *TAG = "online_ui";

/* ---------------------------------------------------------------- 样式常量 */

#define SCR_W 460
#define SCR_H 460

#define COLOR_BG MUSIC_BG
#define COLOR_TEXT MUSIC_WHITE
#define COLOR_DIM MUSIC_MUTED
#define COLOR_ACCENT MUSIC_MINT
#define COLOR_ROW_BG MUSIC_SURFACE
#define COLOR_CHIP_BG MUSIC_SURFACE
#define HEADER_H 112
#define CHIP_H     46
#define CHIP_GAP   10
#define CHIP_Y     (HEADER_H + 6)
#define STATUS_Y   (CHIP_Y + CHIP_H + 8)
#define LIST_Y     (STATUS_Y + 34)
#define ONLINE_LIST_H (SCR_H - LIST_Y)
#define ROW_H      88
#define ROW_GAP    12

/* ---------------------------------------------------------------- 状态 */

static lv_obj_t *s_scr;
static lv_obj_t *s_status;    /* WiFi 那行（可点重连） */
static lv_obj_t *s_hint;      /* 搜索进度 / 结果条数 / 错误 */
static lv_obj_t *s_band;      /* 列表裁剪窗口 */
static lv_obj_t *s_col;       /* 列表内容列 */
static lv_timer_t *s_tick;
static bool s_visible;
static bool s_list_wifi;

static bool s_modal;
static lv_obj_t *s_account;
static atomic_uint s_epoch;
static bool s_busy;
static QueueHandle_t s_done;
static char s_pending_path[208];
static _Atomic(online_stream_t *) s_pending_stream;
static int s_pending_duration;
static int64_t s_pending_id;
static online_track_t s_current;
static bool s_has_track;
static atomic_bool s_buffering;

static void discard_pending_stream(void)
{
    online_stream_t *stream = atomic_exchange(&s_pending_stream, NULL);
    if (stream) online_stream_close(stream);
}

/* 搜索框 + 输入面板（纯英文，LVGL 自带键盘只有 ASCII） */
static lv_obj_t *s_search_box;   /* 页面上的那一条"点这里输入" */
static lv_obj_t *s_search_panel; /* 展开后的面板（输入框 + 键盘） */
static lv_obj_t *s_search_ta;
static lv_obj_t *s_search_kb;

/* 在收到完成通知前，LVGL 只使用已经渲染的行，不再读工作缓冲。 */
static online_track_t s_results[ONLINE_MAX_RESULTS];
static int s_result_count;
static char s_hint_text[128];
static bool s_open_player;
static char s_pend_title[ONLINE_NAME_LEN];
static char s_pend_artist[ONLINE_ARTIST_LEN];

/* ---------------------------------------------------------------- worker */

typedef enum {
    REQ_SEARCH = 0,
    REQ_PLAY,
    REQ_EXTRAS,
} online_req_kind_t;

typedef struct {
    unsigned epoch;
    online_req_kind_t kind;
    char keyword[64];
    int index;          /* REQ_PLAY：s_results 下标 */
} online_req_t;

static QueueHandle_t s_req_q;
static TaskHandle_t s_req_task;

/** 下载落在卡上的目录（不进 /sdcard/music，免得被本地扫描当成常驻曲目） */
#define ONLINE_CACHE_DIR CONFIG_ONLINE_CACHE_DIR

static void set_hint(const char *text)
{
    snprintf(s_hint_text, sizeof(s_hint_text), "%s", (text != NULL) ? text : "");

}

/** 猜扩展名：直链多半以 .mp3/.flac 结尾，取不到就按 .mp3 存（esp-audiocore 按内容探测） */
static void guess_ext(const char *url, char *out, size_t out_len)
{
    const char *end = url + strcspn(url, "?#");
    const char *dot = end;
    while (dot > url && dot[-1] != '/' && dot[-1] != '.') --dot;
    if (dot > url && dot[-1] == '.' && dot < end && end - dot <= 5) {
        --dot;
        bool ok = true;
        for (const char *p = dot + 1; p < end; p++) {
            if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9'))) {
                ok = false;
                break;
            }
        }
        if (ok) {
            snprintf(out, out_len, "%.*s", (int)(end - dot), dot);
            return;
        }
    }
    snprintf(out, out_len, ".mp3");
}

static void do_search(const char *keyword)
{
    set_hint("搜索中…");
    int n = 0;
    esp_err_t err = online_api_search(keyword, s_results, ONLINE_MAX_RESULTS, &n);
    if (err != ESP_OK) {
        if (err == ESP_ERR_INVALID_RESPONSE || err == ESP_ERR_INVALID_SIZE) {
            set_hint("搜索接口响应异常，请重试");
        } else {
            set_hint(s_result_count ? "搜索失败，保留上次结果" : "搜索连接失败，请稍后重试");
        }
        return;
    }
    s_result_count = n;
    if (n == 0) {
        snprintf(s_hint_text, sizeof(s_hint_text), "没有搜到「%s」", keyword);
    } else {
        snprintf(s_hint_text, sizeof(s_hint_text), "「%s」共 %d 首", keyword, n);
    }
    /* 由 worker 统一通知完成 */
}

/* 部分 CDN 返回 PNG，即便 URL 和 MIME 都标为 JPEG。按内容判断，限制解码尺寸。 */
static bool png_to_raw(const char *src, const char *dest, size_t bytes)
{
    if (bytes<24 || bytes>1536*1024) return false;
    FILE *f = fopen(src,"rb");
    if (!f) return false;
    unsigned char *data = heap_caps_malloc(bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    bool ok = data && fread(data,1,bytes,f)==bytes;
    fclose(f);
    unsigned char *rgba = NULL;
    unsigned w=0,h=0;
    if (ok && !memcmp(data,"\x89PNG\r\n\x1a\n",8) && !data[16] && !data[17] && !data[20] && !data[21] &&
        (data[18]*256+data[19])<=768 && (data[22]*256+data[23])<=768) {
        ok = lodepng_decode32(&rgba,&w,&h,data,bytes)==0 && w && h;
    } else ok = false;
    free(data);
    if (!ok) { if (rgba) lv_mem_free(rgba); return false; }
    uint16_t *row = malloc(460*sizeof(uint16_t));
    f = row ? fopen(dest,"wb") : NULL;
    ok = f != NULL;
    unsigned side = w<h ? w : h;
    for (unsigned y=0;ok && y<460;y++) {
        unsigned sy = (h-side)/2+y*side/460;
        for (unsigned x=0;x<460;x++) {
            const unsigned char *p = rgba+4*(sy*w+(w-side)/2+x*side/460);
            row[x] = ((p[0]&248)<<8)|((p[1]&252)<<3)|(p[2]>>3);
        }
        ok = fwrite(row,sizeof(*row),460,f)==460;
    }
    if (f && fclose(f)!=0) ok = false;
    free(row);
    lv_mem_free(rgba);
    return ok;
}

static bool valid_jpeg(const char *path)
{
    FILE *f = fopen(path,"rb");
    if (!f) return false;
    bool ok = fgetc(f)==0xff && fgetc(f)==0xd8 && fseek(f,-2,SEEK_END)==0 &&
              fgetc(f)==0xff && fgetc(f)==0xd9;
    fclose(f);
    return ok;
}

static void cache_extras(int64_t id, const char *dir, unsigned epoch)
{
    char cover[208], lrc[208], tmp[208], pic[512];
    snprintf(cover,sizeof(cover),"%s/cover.jpg",dir);
    snprintf(lrc,sizeof(lrc),"%s/track.lrc",dir);
    snprintf(tmp,sizeof(tmp),"%s/art.tmp",dir);
    char raw[208];
    snprintf(raw,sizeof(raw),"%s/cover.rgb",dir);
    struct stat cached;
    bool has_raw = stat(raw,&cached)==0 && cached.st_size==460*460*2;
    if (!has_raw && !valid_jpeg(cover) && online_api_get_pic_url(id,pic,sizeof(pic))==ESP_OK) {
        size_t bytes = 0;
        if (online_api_download(pic,tmp,&bytes)==ESP_OK) {
            if (valid_jpeg(tmp)) {
                remove(cover);
                if (rename(tmp,cover)==0) ESP_LOGI(TAG,"在线封面已缓存 %u B",(unsigned)bytes);
            } else if (png_to_raw(tmp,raw,bytes)) ESP_LOGI(TAG,"PNG 封面已转 RGB565");
        }
        remove(tmp);
    }
    if (epoch!=atomic_load(&s_epoch) || uxQueueMessagesWaiting(s_req_q)) return;
    struct stat st;
    if (stat(lrc,&st)==0 && st.st_size>=8 && st.st_size!=8191) return;
    char *text = heap_caps_malloc(32768,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if (!text) return;
    if (online_api_get_lyric(id,text,32768)==ESP_OK && strlen(text)<32767) {
        FILE *f = fopen(tmp,"wb");
        if (f) {
            size_t len = strlen(text);
            bool ok = fwrite(text,1,len,f)==len;
            if (fclose(f)==0 && ok) {
                remove(lrc);
                if (rename(tmp,lrc)==0) ESP_LOGI(TAG,"在线歌词已缓存 %u B",(unsigned)len);
            }
            remove(tmp);
        }
    }
    free(text);
}

static bool wait_for_wifi(unsigned epoch)
{
    if (epoch != atomic_load(&s_epoch)) return false;
    if (wifi_mgr_is_connected()) return true;
    if (!lvgl_port_lock(1000)) {
        set_hint("网络忙，请重试");
        return false;
    }
    esp_err_t err = epoch == atomic_load(&s_epoch) ? wifi_mgr_connect() : ESP_ERR_INVALID_STATE;
    lvgl_port_unlock();
    if (err != ESP_OK) {
        set_hint(err == ESP_ERR_NO_MEM ? "内存不足，请稍后重试" : "请先连接 Wi-Fi");
        return false;
    }
    for (int attempt = 0; attempt < 200 && wifi_mgr_busy(); ++attempt) {
        if (epoch != atomic_load(&s_epoch)) return false;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (wifi_mgr_is_connected()) return epoch == atomic_load(&s_epoch);
    set_hint("Wi-Fi 连接失败，请检查网络");
    return false;
}

static void do_play(int index, unsigned epoch)
{
    if (index < -1 || index >= s_result_count) {
        return;
    }

    if (epoch != atomic_load(&s_epoch)) return;
    const online_track_t *t = index == -1 ? &s_current : &s_results[index];
    ESP_LOGI(TAG, "点歌 index=%d id=%lld", index, (long long)t->id);
    char dir[176], path[208], url[512];
    snprintf(dir, sizeof(dir), ONLINE_CACHE_DIR "/%lld", (long long)t->id);
    struct stat st;
    bool cached = false;
    static const char *extensions[] = {".mp3", ".flac", ".aac", ".wav", ".m4a", ".ogg", ".opus"};
    for (size_t slot = 0; slot < sizeof(extensions) / sizeof(extensions[0]); ++slot) {
        snprintf(path, sizeof(path), "%s/track%s", dir, extensions[slot]);
        if (stat(path, &st) == 0 && st.st_size > 64 * 1024) {
            cached = true;
            break;
        }
    }
    if (!cached) {
        if (!wait_for_wifi(epoch)) return;
        esp_err_t result = online_api_get_url(t->id, url, sizeof(url));
        if (result != ESP_OK) {
            if (result == ESP_ERR_NOT_FOUND) set_hint("此曲暂无播放地址，请换一首");
            else if (result == ESP_ERR_INVALID_RESPONSE) set_hint("播放地址接口响应异常");
            else set_hint("无法连接音乐服务，请重试");
            return;
        }
        if (epoch != atomic_load(&s_epoch)) return;
        atomic_store(&s_buffering, true);
        char ext[8];
        guess_ext(url, ext, sizeof(ext));
        mkdir(ONLINE_CACHE_DIR, 0777);
        mkdir(dir, 0777);
        snprintf(path, sizeof(path), "%s/track%s", dir, ext);
    }
    if (cached) {
        ESP_LOGI(TAG, "命中缓存：%s（%ld 字节）", path, (long)st.st_size);
    } else if (online_stream_format(path) == ESPAUDIOCORE_FMT_UNKNOWN) {
        set_hint("正在下载…");
        char temp[224];
        snprintf(temp, sizeof(temp), "%s.part", path);
        size_t bytes = 0;
        esp_err_t err = online_api_download(url, temp, &bytes);
        if (err != ESP_OK || rename(temp, path) != 0) {
            remove(temp);
            /* 下载失败是网络/存储问题，换歌也没用，直接报错退出 */
            set_hint("下载失败（检查 WiFi / 卡空间）");
            return;
        }
        ESP_LOGI(TAG, "下载完成 %u 字节 → %s", (unsigned)bytes, path);
        cached = true;
    }

    if (epoch != atomic_load(&s_epoch)) return;

    if (!cached) {
        online_stream_t *stream = online_stream_open(url, path);
        if (!stream) {
            set_hint("缓冲失败，请检查网络后重试");
            return;
        }
        atomic_store(&s_pending_stream, stream);
        if (epoch != atomic_load(&s_epoch)) {
            discard_pending_stream();
            return;
        }
    }
    s_pending_duration = t->duration_ms;
    s_pending_id = t->id;

    set_hint("正在播放…");
    snprintf(s_pend_title, sizeof(s_pend_title), "%s", t->name);
    snprintf(s_pend_artist, sizeof(s_pend_artist), "%s", t->artist);
    s_open_player = 1;
    snprintf(s_pending_path, sizeof(s_pending_path), "%s", path);

}

static void load_extras(unsigned epoch)
{
    if (epoch != atomic_load(&s_epoch) || !wifi_mgr_is_connected()) return;
    for (int attempt = 0; attempt < 40; ++attempt) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (epoch != atomic_load(&s_epoch) || uxQueueMessagesWaiting(s_req_q)) return;
        if (music_player_is_external() && music_player_is_playing() && music_player_position_ms() > 250) break;
    }
    if (!music_player_is_external() || !music_player_is_playing() || music_player_position_ms() <= 250) return;
    ESP_LOGI(TAG, "音频已输出，位置 %lld ms，内部可用 %u B", (long long)music_player_position_ms(),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    char dir[176];
    snprintf(dir, sizeof(dir), ONLINE_CACHE_DIR "/%lld", (long long)s_pending_id);
    cache_extras(s_pending_id, dir, epoch);
    if (!lvgl_port_lock(500)) return;
    if (epoch == atomic_load(&s_epoch) && !s_busy && music_player_is_external()) {
        if (!lyrics_count()) lyrics_load(s_pending_path);
        cover_art_clear();
        cover_art_set_track(s_pending_path);
        cover_art_fallback();
    }
    lvgl_port_unlock();
}

static void online_task(void *arg)
{
    (void)arg;
    online_req_t req;
    for (;;) {
        if (xQueueReceive(s_req_q, &req, pdMS_TO_TICKS(3000)) != pdTRUE) {
            if (!lvgl_port_lock(500)) continue;
            if (!uxQueueMessagesWaiting(s_req_q)) {
                s_req_task = NULL;
                lvgl_port_unlock();
                vTaskDeleteWithCaps(NULL);
                return;
            }
            lvgl_port_unlock();
            continue;
        }
        if (req.kind == REQ_EXTRAS) {
            load_extras(req.epoch);
            wifi_mgr_release();
            continue;
        }
        /* 联网期间暂停播放：TLS 握手要从内部 RAM 抠几十 KB，
         * 不暂停就会把 SD 读卡死（allocate_dma_buf 失败）。 */
        s_open_player = false;
        music_player_net_enter();
        switch (req.kind) {
        case REQ_SEARCH:
            if (wait_for_wifi(req.epoch)) do_search(req.keyword);
            break;
        case REQ_PLAY:
            do_play(req.index, req.epoch);
            break;
        default:
            break;
        }
        music_player_net_leave();
        wifi_mgr_release();
        xQueueOverwrite(s_done, &req);
    }
}

static bool enqueue_request(const online_req_t *request)
{
    if (!s_req_q || !s_done || !s_tick) return false;
    if (!s_req_task && xTaskCreatePinnedToCoreWithCaps(online_task, "online", 10 * 1024, NULL, 4,
                            &s_req_task, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_req_task = NULL;
        return false;
    }
    wifi_mgr_retain();
    if (xQueueSend(s_req_q, request, 0) == pdTRUE) return true;
    wifi_mgr_release();
    return false;
}

static void post_req(const online_req_t *req)
{
    if (!s_scr || s_modal || music_player_stream_starting()) return;
    if (s_busy) {
        lv_label_set_text(s_hint, "正在处理，请稍候…");
        return;
    }
    atomic_store(&s_buffering, false);
    online_req_t msg = *req;
    msg.epoch = atomic_load(&s_epoch);
    if (!enqueue_request(&msg)) {
        if (!s_visible) player_ui_show_toast("网络任务不可用", 2000);
        lv_label_set_text(s_hint, "网络任务不可用，请重新进入");
        return;
    }
    s_busy = true;
    if (!s_visible) player_ui_show_toast("正在获取歌曲…", 0);
    lv_label_set_text(s_hint, req->kind == REQ_SEARCH ? "搜索中…" : "正在获取歌曲，请稍候…");
}

static void start_search(const char *keyword)
{
    online_req_t req = { .kind = REQ_SEARCH };
    snprintf(req.keyword, sizeof(req.keyword), "%s", keyword);
    post_req(&req);
}

bool online_ui_has_track(void)
{
    return s_has_track;
}

bool online_ui_switching(void)
{
    return s_busy || music_player_stream_starting();
}

bool online_ui_handle_action(player_ui_action_t action)
{
    if (!s_has_track) return false;
    if (action == PLAYER_UI_ACT_ORDER) {
        online_ui_reopen();
        return true;
    }
    if (online_ui_switching()) return true;
    online_req_t req = { .kind = REQ_PLAY, .index = -1 };
    if (action == PLAYER_UI_ACT_PLAY_PAUSE) {
        if (music_player_is_external() && !music_player_external_finished()) return false;
    } else {
        if (!s_result_count) {
            online_ui_reopen();
            return true;
        }
        int index = 0;
        while (index < s_result_count && s_results[index].id != s_current.id) ++index;
        if (index == s_result_count && action == PLAYER_UI_ACT_NEXT) index = -1;
        int step = action == PLAYER_UI_ACT_NEXT ? 1 : -1;
        req.index = (index + step + s_result_count) % s_result_count;
    }
    post_req(&req);
    return true;
}

static void page_swipe_cb(lv_dir_t dir); /* 前置声明：输入面板收起后要装回去 */
static const lv_font_t *ui_font(void);   /* 前置声明：下面要建输入框和键盘 */
static void cancel_clicked_cb(lv_event_t *e);

/**
 * 收起输入面板。
 * 面板是挂在页面上的浮层（不是独立屏幕），删掉后页面的滑动手势要重新挂回来，
 * 否则这一页从此再也滑不动（歌词页踩过同样的坑）。
 */
static void search_panel_close(void)
{
    if (s_search_panel == NULL) {
        return;
    }
    lv_keyboard_set_textarea(s_search_kb, NULL);
    lv_obj_add_flag(s_search_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_parent(s_search_panel, lv_layer_top());
    lv_obj_del_async(s_search_panel);
    s_search_panel = NULL;
    s_search_ta = NULL;
    s_search_kb = NULL;
    lvgl_port_set_swipe_cb(page_swipe_cb);
    if (s_search_box != NULL) {
        lv_obj_clear_flag(s_search_box, LV_OBJ_FLAG_HIDDEN);
    }
}

/**
 * 键盘事件：打完点"确定"就走搜索，点"取消"（LVGL 键盘只有确定/退格，取消来自外部）就收起。
 * 注意键盘的 LV_EVENT_READY 只有点了右下角那个 √ 才发。
 */
static void search_kb_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        const char *kw = (s_search_ta != NULL) ? lv_textarea_get_text(s_search_ta) : "";
        if (kw == NULL || kw[0] == '\0') {
            lv_label_set_text(s_hint, "请输入英文关键词");
            return;
        }
        char copy[64];
        snprintf(copy, sizeof(copy), "%s", kw);
        search_panel_close();
        start_search(copy);
    } else if (code == LV_EVENT_CANCEL) {
        search_panel_close();
    }
}

/**
 * 打开搜索面板：底部一块面板，上面一行输入框、下面 LVGL 键盘。
 * 键盘固定 TEXT_LOWER（英文大小写 + 数字 + 常用符号），输入框也用 accepted_chars 兜一层，
 * 免得用户切到符号页打出中文输入法用不到的全角字符。
 */
static void search_panel_open(void)
{
    if (s_search_panel != NULL) {
        return;
    }
    if (s_search_box != NULL) {
        lv_obj_add_flag(s_search_box, LV_OBJ_FLAG_HIDDEN);
    }
    lvgl_port_set_swipe_cb(NULL); /* 打字时别让滑动把页面带走 */

    s_search_panel = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_search_panel);
    lv_obj_set_size(s_search_panel, SCR_W, 316);
    lv_obj_align(s_search_panel, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(s_search_panel, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_search_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_search_panel, lv_color_hex(COLOR_CHIP_BG), 0);
    lv_obj_set_style_border_width(s_search_panel, 2, 0);
    lv_obj_set_style_border_side(s_search_panel, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_radius(s_search_panel, 0, 0);
    lv_obj_set_scrollable(s_search_panel, false);

    s_search_ta = lv_textarea_create(s_search_panel);
    lv_obj_set_size(s_search_ta, SCR_W - 144, 48);
    lv_obj_align(s_search_ta, LV_ALIGN_TOP_LEFT, 14, 8);
    lv_textarea_set_one_line(s_search_ta, true);
    lv_textarea_set_max_length(s_search_ta, 40);
    lv_textarea_set_placeholder_text(s_search_ta, "输入歌名或歌手");
    /* 只收 ASCII：中文得靠中文输入法，这台机器上没有（要搜中文歌就先用英文关键词或歌手拼音） */
    lv_textarea_set_accepted_chars(s_search_ta,
                                   "0123456789"
                                   "abcdefghijklmnopqrstuvwxyz"
                                   "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                   " -_&.+()'");
    lv_obj_set_style_bg_color(s_search_ta, lv_color_hex(COLOR_CHIP_BG), 0);
    lv_obj_set_style_bg_opa(s_search_ta, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(s_search_ta, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_text_font(s_search_ta, ui_font(), 0);
    lv_obj_set_style_radius(s_search_ta, 12, 0);
    lv_obj_set_style_pad_hor(s_search_ta, 12, 0);
    lv_obj_set_style_border_width(s_search_ta, 0, 0);

    /* 右上角"取消"：LVGL 键盘上只有 √ 和退格，没有关闭键，不给一个就收不起来 */
    lv_obj_t *cancel = lv_obj_create(s_search_panel);
    lv_obj_remove_style_all(cancel);
    lv_obj_set_size(cancel, 112, 48);
    lv_obj_align(cancel, LV_ALIGN_TOP_RIGHT, -14, 8);
    lv_obj_set_style_bg_color(cancel, lv_color_hex(COLOR_CHIP_BG), 0);
    lv_obj_set_style_bg_opa(cancel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(cancel, 12, 0);
    lv_obj_set_clickable(cancel, true);
    lv_obj_add_event_cb(cancel, cancel_clicked_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cancel_label = lv_label_create(cancel);
    lv_label_set_text(cancel_label, "取消");
    lv_obj_set_style_text_font(cancel_label, ui_font(), 0);
    lv_obj_set_style_text_color(cancel_label, lv_color_hex(COLOR_DIM), 0);
    lv_obj_center(cancel_label);

    s_search_kb = lv_keyboard_create(s_search_panel);
    lv_obj_set_size(s_search_kb, SCR_W, 248);
    lv_obj_align(s_search_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_mode(s_search_kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_keyboard_set_textarea(s_search_kb, s_search_ta);
    lv_obj_set_style_bg_color(s_search_kb, lv_color_hex(COLOR_CHIP_BG), 0);
    lv_obj_set_style_bg_opa(s_search_kb, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(s_search_kb, search_kb_cb, LV_EVENT_ALL, NULL);

    lv_obj_add_state(s_search_ta, LV_STATE_FOCUSED);
}

/** 点页面上的搜索条 → 展开输入面板 */
static void search_box_cb(lv_event_t *e)
{
    (void)e;
    if (!s_modal && !s_busy && !lvgl_port_touch_moved()) search_panel_open();
}

/** 面板右上角"取消" */
static void cancel_clicked_cb(lv_event_t *e)
{
    (void)e;
    if (lvgl_port_touch_moved()) {
        return;
    }
    search_panel_close();
}

/* ---------------------------------------------------------------- 界面 */

static const lv_font_t *ui_font(void)
{
    const lv_font_t *f = font_ttf_get();
    return (f != NULL) ? f : &font_menu_30;
}

/* 前置声明：build_row 里要挂回调，回调定义在后面 */
static void row_clicked_cb(lv_event_t *e);
static void back_clicked_cb(lv_event_t *e);

/** 列表行：歌名一行（TTF），歌手一行（灰、小一号） */
static void build_row(int i)
{
    const online_track_t *t = &s_results[i];

    lv_obj_t *row = lv_obj_create(s_col);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, SCR_W - 2 * 24, ROW_H);
    lv_obj_set_style_bg_color(row, lv_color_hex(COLOR_ROW_BG), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, 14, 0);
    lv_obj_set_style_pad_hor(row, 14, 0);
    lv_obj_set_style_pad_ver(row, 6, 0);
    lv_obj_set_scrollable(row, false);
    lv_obj_set_clickable(row, true);
    lv_obj_add_event_cb(row, row_clicked_cb, LV_EVENT_CLICKED, (void *)(lv_intptr_t)i);

    lv_obj_t *title = lv_label_create(row);
    lv_label_set_text(title, t->name[0] ? t->name : "(未知歌名)");
    lv_obj_set_style_text_font(title, ui_font(), 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_TEXT), 0);
    lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(title, SCR_W - 2 * 24 - 28);
    lv_obj_set_height(title, 34);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 0, 0);

    lv_obj_t *sub = lv_label_create(row);
    lv_label_set_text(sub, t->artist[0] ? t->artist : "未知歌手");
    lv_obj_set_style_text_font(sub, ui_font(), 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(COLOR_DIM), 0);
    lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(sub, SCR_W - 2 * 24 - 28);
    lv_obj_set_height(sub, 30);
    lv_obj_align(sub, LV_ALIGN_BOTTOM_LEFT, 0, 0);
}

static void rebuild_list(void)
{
    if (s_col == NULL) {
        return;
    }
    lv_obj_clean(s_col);
    for (int i = 0; i < s_result_count; i++) {
        build_row(i);
    }
}

static void back_clicked_cb(lv_event_t *e)
{
    (void)e;
    online_ui_hide();
}

static void row_clicked_cb(lv_event_t *e)
{
    if (lvgl_port_touch_moved()) {
        return; /* 刚才是滑动，不是点击 */
    }
    int index = (int)(lv_intptr_t)lv_event_get_user_data(e);
    ESP_LOGI(TAG, "点击歌曲行 %d", index);
    online_req_t req = { .kind = REQ_PLAY, .index = index };
    post_req(&req);

}

static void refresh_actions(void)
{
    const bool connected = wifi_mgr_is_connected();
    const char *net = connected ? "Wi-Fi 已连接" : "连接 Wi-Fi";
    const char *account = online_login_is_logged_in() ? "我的账号" : "扫码登录";
    if (strcmp(lv_label_get_text(s_status), net)) {
        lv_label_set_text(s_status, net);
        lv_obj_set_style_text_color(s_status, lv_color_hex(connected ? MUSIC_MINT : MUSIC_SKY), 0);
    }
    if (strcmp(lv_label_get_text(s_account), account)) lv_label_set_text(s_account, account);
}

static void modal_closed(void)
{
    s_modal = false;
    if (!s_visible) return;
    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(page_swipe_cb);
    refresh_actions();
}

static void action_cb(lv_event_t *e)
{
    if (s_modal || s_search_panel || lvgl_port_touch_moved()) return;
    if (s_busy) {
        lv_label_set_text(s_hint, "网络请求中，请稍候");
        return;
    }
    bool account = lv_event_get_user_data(e) != NULL;
    s_modal = true;
    lvgl_port_set_swipe_cb(NULL);
    if (account) login_ui_show(s_scr, modal_closed);
    else wifi_ui_show(s_scr, modal_closed);
}

static lv_obj_t *action_button(bool account)
{
    lv_obj_t *btn = lv_obj_create(s_scr);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, 200, 50);
    lv_obj_set_pos(btn, account ? 236 : 24, 58);
    lv_obj_set_scrollable(btn, false);
    lv_obj_set_clickable(btn, true);
    lv_obj_set_style_radius(btn, 15, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(MUSIC_SURFACE), 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(MUSIC_PRESSED), LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn, action_cb, LV_EVENT_CLICKED, account ? &s_account : NULL);
    lv_obj_t *label = lv_label_create(btn);
    lv_obj_set_style_text_font(label, ui_font(), 0);
    lv_obj_set_style_text_color(label, lv_color_hex(MUSIC_LILAC), 0);
    lv_obj_center(label);
    return label;
}

static void release_list_wifi(void)
{
    if (!s_list_wifi) return;
    s_list_wifi = false;
    wifi_mgr_release();
}

static void set_list_visible(bool visible)
{
    if (s_visible == visible) return;
    s_visible = visible;
    if (visible) {
        s_list_wifi = wifi_mgr_connect() == ESP_OK;
        if (s_list_wifi) wifi_mgr_retain();
    } else {
        release_list_wifi();
    }
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    if (s_list_wifi && lv_disp_get_inactive_time(NULL) >= 30000) release_list_wifi();
    if (s_modal || s_search_panel) return;
    if (s_visible) refresh_actions();
    online_req_t done;
    if (!s_busy || !s_done) return;
    if (atomic_exchange(&s_buffering, false)) lv_label_set_text(s_hint, "正在缓冲音频…");
    if (!xQueueReceive(s_done, &done, 0)) return;
    s_busy = false;
    if (done.epoch != atomic_load(&s_epoch)) {
        s_result_count = 0;
        lv_label_set_text(s_hint, "请输入关键词搜索歌曲");
        return;
    }
    if (done.kind == REQ_SEARCH) rebuild_list();
    lv_label_set_text(s_hint, s_hint_text);
    if (!s_visible && !s_open_player) player_ui_show_toast(s_hint_text, 3000);
    if (s_open_player) {
        s_open_player = false;
        online_stream_t *stream = atomic_exchange(&s_pending_stream, NULL);
        if (!music_player_post_stream(stream, s_pending_path, s_pend_title, s_pend_artist, s_pending_duration)) {
            if (stream) online_stream_close(stream);
            if (!s_visible) player_ui_show_toast("播放器忙，请重试", 2000);
            lv_label_set_text(s_hint, "播放器忙，请重试");
            return;
        }
        if (done.index >= 0) s_current = s_results[done.index];
        s_has_track = true;
        bool open_player = s_visible && lv_scr_act() == s_scr && !s_modal && !s_search_panel;
        if (open_player) set_list_visible(false);
        player_ui_hide_toast();
        player_ui_set_track_info(s_pend_title, s_pend_artist, "ONLINE | 读取中…");
        player_ui_set_time("0:00", "0:00");
        player_ui_set_progress(0);
        if (open_player) player_ui_resume();
        online_req_t extra = { .kind = REQ_EXTRAS, .epoch = done.epoch };
        enqueue_request(&extra);
    }
}

static void page_swipe_cb(lv_dir_t dir)
{
    if (dir == LV_DIR_LEFT) {
        if (s_busy) return;
        if (!s_has_track) {
            lv_label_set_text(s_hint, "请先选择歌曲");
            return;
        }
        set_list_visible(false);
        player_ui_resume();
    } else if (dir == LV_DIR_RIGHT) {
        online_ui_hide();
    }
}

/** 从在线播放页回到列表：列表页一直活着，切回前台即可（保留搜索结果与滚动位置） */
void online_ui_reopen(void)
{
    if (s_scr == NULL) {
        online_ui_show();
        return;
    }
    set_list_visible(true);
    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(page_swipe_cb);
    lv_screen_load(s_scr);
    ESP_LOGI(TAG, "在线音乐页已重新回到前台");
}

void online_ui_show(void)
{
    if (s_scr != NULL) return;

    /* 进在线音乐页就停掉本地播放并释放解码资源：
     * TLS 握手要从内部 RAM 抠几十 KB，解码任务还占着栈与 I2S DMA，
     * 两边抢起来 SD 读不动、声音也断断续续。 */
    music_player_release();

    if (s_req_q == NULL) {
        s_req_q = xQueueCreate(1, sizeof(online_req_t));
    }
    if (!s_done) s_done = xQueueCreate(1, sizeof(online_req_t));

    s_scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_scr);
    lv_obj_set_size(s_scr, SCR_W, SCR_H);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr, false);

    /* 顶部：返回箭头 + 标题 */
    lv_obj_t *back = lv_label_create(s_scr);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_26, 0);
    lv_obj_set_style_text_color(back, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 16, 18);
    lv_obj_set_clickable(back, true);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, back_clicked_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = lv_label_create(s_scr);
    lv_label_set_text(title, "在线音乐");
    lv_obj_set_style_text_font(title, ui_font(), 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 14);

    s_status = action_button(false);
    s_account = action_button(true);
    refresh_actions();

    /* 搜索条：点一下从底部升起输入框 + LVGL 键盘（纯英文） */
    s_search_box = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_search_box);
    lv_obj_set_size(s_search_box, SCR_W - 48, CHIP_H);
    lv_obj_align(s_search_box, LV_ALIGN_TOP_MID, 0, CHIP_Y);
    lv_obj_set_style_bg_color(s_search_box, lv_color_hex(COLOR_CHIP_BG), 0);
    lv_obj_set_style_bg_opa(s_search_box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_search_box, 23, 0);
    lv_obj_set_style_border_color(s_search_box, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_set_style_border_width(s_search_box, 1, 0);
    lv_obj_set_style_pad_hor(s_search_box, 18, 0);
    lv_obj_set_clickable(s_search_box, true);
    lv_obj_add_event_cb(s_search_box, search_box_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *box_label = lv_label_create(s_search_box);
    lv_label_set_text(box_label, "输入歌名或歌手（英文）");
    lv_obj_set_style_text_font(box_label, ui_font(), 0);
    lv_obj_set_style_text_color(box_label, lv_color_hex(COLOR_DIM), 0);
    lv_obj_center(box_label);

    /* 提示行 */
    s_hint = lv_label_create(s_scr);
    lv_obj_set_width(s_hint, SCR_W - 48);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(s_hint, 34);
    lv_label_set_text(s_hint, s_busy ? "正在结束上次请求…" : "输入关键词搜索歌曲");
    lv_obj_set_style_text_font(s_hint, ui_font(), 0);
    lv_obj_set_style_text_color(s_hint, lv_color_hex(COLOR_DIM), 0);
    lv_obj_align(s_hint, LV_ALIGN_TOP_LEFT, 24, STATUS_Y);

    /* 列表：裁剪窗口 + 竖向 flex 列 */
    s_band = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_band);
    lv_obj_set_pos(s_band, 0, LIST_Y);
    lv_obj_set_size(s_band, SCR_W, ONLINE_LIST_H);
    lv_obj_set_scrollable(s_band, true);
    lv_obj_set_scroll_dir(s_band, LV_DIR_VER);
    lv_obj_set_style_pad_hor(s_band, 24, 0);
    lv_obj_set_style_pad_ver(s_band, 6, 0);

    s_col = lv_obj_create(s_band);
    lv_obj_remove_style_all(s_col);
    lv_obj_set_width(s_col, SCR_W - 2 * 24);
    lv_obj_set_height(s_col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_col, ROW_GAP, 0);

    if (!s_busy && s_result_count > 0) {
        rebuild_list();
        lv_label_set_text(s_hint, s_hint_text);
    }

    lv_screen_load(s_scr);
    lvgl_port_set_swipe_cb(page_swipe_cb);

    if (s_tick == NULL) {
        s_tick = lv_timer_create(tick_cb, 200, NULL);
    }

    set_list_visible(true);
    ESP_LOGI(TAG, "在线音乐页已打开（WiFi %s）", wifi_mgr_is_connected() ? "已连接" : "未连接");
}

/* 临时调试用：从代码触发一次搜索（自测/无触摸时验证链路） */
/* 临时调试用：从代码触发点第一首（验证 直链 → 下载 → 播放） */
void online_ui_debug_play(int idx)
{
    if (s_visible != true) {
        ESP_LOGW(TAG, "自测：页面没开，忽略播放在线曲目");
        return;
    }
    if (s_busy) return;
    if (idx < 0 || idx >= s_result_count) {
        ESP_LOGW(TAG, "自测：下标 %d 越界（当前 %d 条）", idx, s_result_count);
        return;
    }
    online_req_t req = { .kind = REQ_PLAY, .index = idx };
    post_req(&req);
    ESP_LOGI(TAG, "自测：请求播放在线曲目 [%d]", idx);
}

void online_ui_debug_search(const char *kw)
{
    if (kw == NULL || s_visible != true) {
        return;
    }
    start_search(kw);
}
void online_ui_hide(void)
{
    if (!s_visible || s_modal) return;
    if (s_has_track && online_ui_switching()) {
        lv_label_set_text(s_hint, "正在切换，请稍候…");
        return;
    }
    atomic_fetch_add(&s_epoch, 1);
    discard_pending_stream();
    if (s_has_track) {
        s_has_track = false;
        music_player_release();
        player_ui_set_track_info("", "", "");
        player_ui_hide_toast();
    }
    set_list_visible(false);
    lvgl_port_set_swipe_cb(NULL);
    player_ui_resume(); /* 先把播放页切回来，再删自己的屏幕 */
    if (s_tick != NULL) {
        lv_timer_delete(s_tick);
        s_tick = NULL;
    }
    if (s_scr != NULL) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    s_account = NULL;
    s_search_box = NULL;
    s_search_panel = NULL;
    s_search_ta = NULL;
    s_search_kb = NULL;
    s_band = NULL;
    s_col = NULL;
    s_status = NULL;
    s_hint = NULL;
    ESP_LOGI(TAG, "在线音乐页已关闭");
}

bool online_ui_list_visible(void)
{
    return s_visible && !s_modal && !s_search_panel && s_scr == lv_scr_act();
}

bool online_ui_is_visible(void)
{
    return s_visible;
}

