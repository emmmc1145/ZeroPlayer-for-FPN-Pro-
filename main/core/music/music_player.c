#include "core/music/music_player.h"

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "core/hardware/audio/audio_out.h"
#include "core/music/cover_art.h"
#include "core/music/lyrics.h"
#include "core/network/online_stream.h"
#include "core/ui/lvgl_port.h"
#include "core/music/local_eq.h"
#include "core/network/bt_music.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "espaudiocore.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "ui/player_ui.h"
#include "ui/lyrics_ui.h"

static const char *TAG = "music";


#define MUSIC_NAME_LEN   96
#define MUSIC_PATH_LEN   192

/* 界面刷新节拍：进度条和时间文字 400ms 更新一次足够顺滑，
   也远低于 LVGL 的 16ms 刷新，不会和绘制抢 CPU。 */
#define MUSIC_UI_PERIOD_MS 400

#define MUSIC_MAX_FOLDERS 1024
#define TRACK_BLOCK_SIZE 128
#define PATH_BUCKETS 4096

typedef struct {
    char path[MUSIC_PATH_LEN];
    uint8_t name_offset;
    int16_t folder;
    int16_t next;
    int16_t position;
} track_entry_t;

typedef struct {
    char name[MUSIC_PATH_LEN];
    uint16_t count;
} folder_entry_t;

typedef struct {
    track_entry_t *blocks[(MUSIC_MAX_TRACKS + TRACK_BLOCK_SIZE - 1) / TRACK_BLOCK_SIZE];
    folder_entry_t folders[MUSIC_MAX_FOLDERS];
    int16_t buckets[PATH_BUCKETS];
    uint16_t playlist[MUSIC_MAX_TRACKS];
    uint16_t permutation[MUSIC_MAX_TRACKS];
    uint16_t root_count;
} library_t;

_Static_assert(MUSIC_MAX_TRACKS <= INT16_MAX && MUSIC_PATH_LEN <= UINT8_MAX, "library index size");
static library_t *s_library;
static bool s_incomplete;
static int  s_folder_count;

static int s_count;
static int s_cur = -1;
static bool s_paused;
static volatile bool s_eos;      /* 解码任务里置位，LVGL 定时器里消费 */
static volatile bool s_error;    /* 同上：解码错误 */
static uint32_t s_dac_rate;      /* 已经同步给 DAC 的采样率 */
static uint32_t s_rate;          /* 当前曲目的真实采样率（给顶部信息用） */
static uint8_t  s_bits;          /* 当前曲目的源位深 */
static uint8_t  s_ch;            /* 声道数 */
static bool     s_info_dirty;    /* 曲目信息变了，下一拍刷到界面上 */

/* 在线歌曲：不在 SD 卡的扫描列表里，播的是下载到卡上的临时文件，
   歌名/歌手来自接口而不是文件名，所以要单独记一份给顶部信息用。 */
#define MUSIC_ARTIST_LEN 96
static bool s_external;
static int s_external_duration;
static atomic_bool s_external_finished;
static atomic_bool s_stream_starting;
static char s_ext_title[MUSIC_NAME_LEN];
static char s_ext_artist[MUSIC_ARTIST_LEN];

/* 当前曲目的元数据歌名/演唱者：每首起播时清空，等解码器读出标签再填。
   界面（播放页顶部、歌词页顶栏）优先用这两个，没有才退回文件名。 */
static char s_meta_title[MUSIC_NAME_LEN];
static char s_meta_artist[MUSIC_ARTIST_LEN];
static volatile bool s_meta_dirty; /* 元数据变了：让 LVGL 定时器下一拍补刷顶部 */

/* ---------- 播放列表（列表页里勾选进来的曲目） ----------
 * 默认就是"全部曲目按扫描顺序"，所以不勾选时行为与以前完全一致；
 * 用户在列表页长按多选、点"确定"会把选中的曲目追加进来。
 * 顺序播放在这张表里走，随机播放仍然洗全库的牌。 */

static int s_playlist_len;
static int s_playlist_pos;

/* ---------- 播放顺序（左下角图标） ---------- */
static music_order_t s_order = MUSIC_ORDER_SEQ; /* 默认顺序播放，NVS 里存过就用存的 */

/* 随机播放：把无限播放序列切成"每 N 首一块"，每块用块号做种子洗一次牌
 * （nightplayer 的 shuffle_player 同款思路）。逻辑位置 pos 对应
 * 块号 = pos / N、块内偏移 = pos % N，所以"上一首"只要 pos-1、
 * 断点续播只要存一个 uint64。只缓存当前这一块的排列。 */
#define ORDER_NVS_NS  "music"
#define ORDER_NVS_KEY "order"
static uint64_t s_shuffle_pos;                    /* 当前逻辑位置 */
static uint32_t s_shuffle_salt;                   /* 本次随机的盐：每次切进随机都换一批牌 */

static uint32_t s_perm_block = UINT32_MAX;        /* 缓存的是哪一块 */

static void apply_track_info(void); /* 把歌名/格式/采样率刷到播放页顶部 */
static lv_timer_t *s_ui_timer;

/* 封面兜底：起播后等这么久还没有内嵌封面，就去找同目录封面/占位图。
   1.2s 足够让解码器把 ID3/FLAC PICTURE/covr 读完（实测封面回调在起播后 100~200ms）。 */
#define MUSIC_COVER_FALLBACK_MS 1200
static uint32_t s_play_start_ms;      /* 起播时刻（lv_tick_get）：裁封面兜底的计时起点 */
static bool s_fallback_requested;     /* 本曲已经请求过兜底，避免反复触发 */

/* 播放命令队列：按钮回调只投递命令，真正的开销（停止解码、重新打开文件、
   读 ID3、解封面）全部在这个独立任务里做，界面线程永远不被拖住。 */
typedef enum {
    MUSIC_CMD_PLAY_PAUSE = 0,
    MUSIC_CMD_REMOTE_PLAY,
    MUSIC_CMD_REMOTE_PAUSE,
    MUSIC_CMD_STOP,
    MUSIC_CMD_SEEK,
    MUSIC_CMD_PREV,
    MUSIC_CMD_NEXT,
    MUSIC_CMD_PLAY_INDEX, /* 指定下标起播（歌单里点一首） */
    MUSIC_CMD_PLAY_PATH,  /* 指定文件路径起播（在线音乐下载完的临时文件） */
} music_cmd_t;

/** 队列元素：命令 + 一个附带参数（目前只有 PLAY_INDEX 用） */
typedef struct {
    music_cmd_t cmd;
    uint32_t session;
    int arg;
    /* PLAY_PATH 用：在线歌曲下载完的本地路径 + 显示用的歌名/歌手。
       放字符串而不是指针：队列是值拷贝，投递方（界面任务）返回后栈就没了。 */
    online_stream_t *stream;
    char path[208];
    char title[MUSIC_NAME_LEN];
    char artist[96];
} music_cmd_msg_t;

/* 遇到打不开/解不了的曲目：顶部提示停留这么久，然后自动跳下一首。
   5 秒是用户明确要求的值——足够读完提示，又不至于让整机看起来卡住。 */
#define MUSIC_SKIP_DELAY_MS 5000
static bool s_skip_pending;      /* 已经排好"到点跳下一首" */
static uint32_t s_skip_at_ms;    /* 到点时刻（lv_tick_get 单位） */
static int s_fail_streak;        /* 连续失败曲目数：全盘都坏时不要无限循环 */
static bool s_player_stopping;   /* 正在主动 stop()：这期间解码器的 ERROR 是正常中断，不是文件坏 */
static int64_t s_ignore_err_until_us;  /* stop() 之后的一小段时间内，迟到的 ERROR 也当噪声（见 on_player_event） */
static bool s_rate_skip_done;    /* 本曲已因采样率超限跳过，避免每拍重复投递 */

/* 提示条的"待办"：控制任务/底部上下文**不能**去拿 LVGL 锁——开机自动播放时
   main 正持有那把锁，再拿一次就是死锁（FreeRTOS 会直接断言）。所以这里只登记
   意图，由 LVGL 任务里的 ui_timer_cb 真正执行（那时它天然持锁）。 */
static bool s_toast_pending;
static bool s_toast_hide_pending;
static char s_toast_text[96];
static uint32_t s_toast_hide_ms;

#define MUSIC_CMD_QUEUE_LEN 8
#define MUSIC_CMD_TASK_STACK (10 * 1024)
#define MUSIC_CMD_TASK_PRIO  4
#define MUSIC_CMD_TASK_CORE  0 /* 解码任务在 CPU1，控制任务放 CPU0 */

static QueueHandle_t s_cmd_q;
static TaskHandle_t s_cmd_task;
static atomic_uint s_seek_session;
static atomic_bool s_seek_pending;
static atomic_bool s_seekable;

uint32_t music_player_seek_session(void)
{
    return atomic_load(&s_seekable) ? atomic_load(&s_seek_session) : 0;
}

bool music_player_seek_pending(void)
{
    return atomic_load(&s_seek_pending);
}

bool music_player_post_seek(uint32_t session, int32_t target_ms)
{
    if (!s_cmd_q || !session || session != music_player_seek_session() || target_ms < 0 ||
        atomic_exchange(&s_seek_pending, true)) return false;
    music_cmd_msg_t msg = { .cmd = MUSIC_CMD_SEEK, .session = session, .arg = target_ms };
    if (xQueueSend(s_cmd_q, &msg, 0) == pdTRUE) return true;
    atomic_store(&s_seek_pending, false);
    return false;
}

/** 投递一条播放命令（不阻塞：队列满时丢掉最新的一条） */
static void post_cmd_arg(music_cmd_t cmd, int arg)
{
    if (s_cmd_q != NULL) {
        music_cmd_msg_t msg = { .cmd = cmd, .arg = arg };
        (void)xQueueSend(s_cmd_q, &msg, 0);
    }
}

bool music_player_post_stop(void)
{
    music_cmd_msg_t msg = { .cmd = MUSIC_CMD_STOP };
    return s_cmd_q && xQueueSend(s_cmd_q, &msg, 0) == pdTRUE;
}

static void post_cmd(music_cmd_t cmd)
{
    post_cmd_arg(cmd, 0);
}

/** 投递"播放这个文件"（在线音乐用；路径/歌名/歌手都随消息拷过去） */
static esp_err_t play_external(const char *path, const char *title, const char *artist,
                               online_stream_t *stream, int duration_ms);

bool music_player_post_stream(online_stream_t *stream, const char *path,
                              const char *title, const char *artist, int duration_ms)
{
    if (s_cmd_q == NULL || path == NULL) {
        return false;
    }
    music_cmd_msg_t msg = { .cmd = MUSIC_CMD_PLAY_PATH, .arg = duration_ms, .stream = stream };
    snprintf(msg.path, sizeof(msg.path), "%s", path);
    snprintf(msg.title, sizeof(msg.title), "%s", (title != NULL) ? title : "");
    snprintf(msg.artist, sizeof(msg.artist), "%s", (artist != NULL) ? artist : "");
    if (atomic_exchange(&s_stream_starting, true)) return false;
    if (xQueueSend(s_cmd_q, &msg, 0) == pdTRUE) return true;
    atomic_store(&s_stream_starting, false);
    return false;
}

bool music_player_stream_starting(void)
{
    return atomic_load(&s_stream_starting);
}

/** 判断扩展名是不是本播放器认识的音频格式 */
static bool is_audio_file(const char *name)
{
    static const char *exts[] = { ".mp3", ".flac", ".wav", ".aac", ".ogg",
                                  ".opus", ".wv", ".m4a", ".mp2" };
    const char *dot = strrchr(name, '.');
    if (dot == NULL) {
        return false;
    }
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        if (strcasecmp(dot, exts[i]) == 0) {
            return true;
        }
    }
    return false;
}

static track_entry_t *track_at(int index)
{
    return &s_library->blocks[index / TRACK_BLOCK_SIZE][index % TRACK_BLOCK_SIZE];
}

static unsigned path_bucket(const char *path)
{
    uint32_t hash = 2166136261u;
    while (*path) hash = (hash ^ (uint8_t)*path++) * 16777619u;
    return hash % PATH_BUCKETS;
}

static int find_track(const char *path)
{
    if (!s_library) return -1;
    for (int index = s_library->buckets[path_bucket(path)]; index >= 0; index = track_at(index)->next) {
        if (strcmp(track_at(index)->path, path) == 0) return index;
    }
    return -1;
}

static void build_track_path(int idx, char *out, size_t out_len)
{
    strlcpy(out, track_at(idx)->path, out_len);
}

static bool add_track(const char *path, int folder)
{
    if (s_count >= MUSIC_MAX_TRACKS) return false;
    const int block = s_count / TRACK_BLOCK_SIZE;
    if (!s_library->blocks[block]) {
        s_library->blocks[block] = heap_caps_malloc(TRACK_BLOCK_SIZE * sizeof(track_entry_t),
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_library->blocks[block]) return false;
    }
    track_entry_t *track = track_at(s_count);
    strlcpy(track->path, path, sizeof(track->path));
    track->name_offset = (uint8_t)(strrchr(path, '/') + 1 - path);
    track->folder = folder;
    track->position = -1;
    const unsigned bucket = path_bucket(path);
    track->next = s_library->buckets[bucket];
    s_library->buckets[bucket] = s_count++;
    if (folder < 0) s_library->root_count++;
    else s_library->folders[folder].count++;
    return true;
}

static bool scan_dir(const char *dir, int folder)
{
    DIR *directory = opendir(dir);
    if (!directory) {
        s_incomplete = true;
        return true;
    }
    bool more = true;
    while (more) {
        errno = 0;
        struct dirent *entry = readdir(directory);
        if (!entry) {
            if (errno) s_incomplete = true;
            break;
        }
        if (entry->d_name[0] == '.') continue;
        if (entry->d_type == DT_REG && !is_audio_file(entry->d_name)) continue;
        char path[MUSIC_PATH_LEN];
        size_t length = strlen(dir);
        if (length + 1 + strlen(entry->d_name) >= sizeof(path)) {
            s_incomplete = true;
            continue;
        }
        memcpy(path, dir, length);
        path[length] = '/';
        strcpy(path + length + 1, entry->d_name);
        bool subdir = entry->d_type == DT_DIR;
        if (entry->d_type == DT_UNKNOWN) {
            struct stat info;
            if (stat(path, &info) != 0) {
                s_incomplete = true;
                continue;
            }
            subdir = S_ISDIR(info.st_mode);
        }
        if (subdir) {
            if (s_folder_count >= MUSIC_MAX_FOLDERS) {
                s_incomplete = true;
                continue;
            }
            folder_entry_t *child = &s_library->folders[s_folder_count++];
            strcpy(child->name, path + strlen(CONFIG_MUSIC_DIR) + 1);
            child->count = 0;
        } else if (is_audio_file(entry->d_name)) {
            more = add_track(path, folder);
            if (!more) s_incomplete = true;
        }
    }
    closedir(directory);
    return more;
}

/** 判断一条元数据是不是"歌名"（ID3 TIT2、Vorbis TITLE、M4A Title） */
static bool is_title_meta(const espaudiocore_meta_t *meta)
{
    if (meta == NULL || meta->type == NULL || meta->is_binary || meta->data == NULL) {
        return false;
    }
    return strcasecmp(meta->type, "TIT2") == 0 || strcasecmp(meta->type, "TITLE") == 0 ||
           strcasecmp(meta->type, "TT2") == 0;
}

/** 判断一条元数据是不是"演唱者"（ID3 TPE1、Vorbis ARTIST、M4A Artist） */
static bool is_artist_meta(const espaudiocore_meta_t *meta)
{
    if (meta == NULL || meta->type == NULL || meta->is_binary || meta->data == NULL) {
        return false;
    }
    return strcasecmp(meta->type, "TPE1") == 0 || strcasecmp(meta->type, "ARTIST") == 0 ||
           strcasecmp(meta->type, "ALBUMARTIST") == 0 || strcasecmp(meta->type, "TP1") == 0;
}

/** 把元数据文本拷进目标字符串（去尾部空白；数据不保证以 NUL 结尾，按 len 取） */
static void copy_meta_text(char *dst, size_t dst_len, const espaudiocore_meta_t *meta)
{
    size_t n = meta->len;
    if (n >= dst_len) {
        n = dst_len - 1;
    }
    memcpy(dst, meta->data, n);
    dst[n] = '\0';
    while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\t' || dst[n - 1] == '\0')) {
        dst[--n] = '\0';
    }
}

/** 判断一条元数据是不是歌词标签（ID3 USLT/SYLT、v2.2 SLT、M4A ©lyr） */
static bool is_lyrics_meta(const espaudiocore_meta_t *meta)
{
    if (meta == NULL || meta->type == NULL || meta->is_binary || meta->data == NULL) {
        return false;
    }
    return strcasecmp(meta->type, "USLT") == 0 || strcasecmp(meta->type, "SYLT") == 0 ||
           strcasecmp(meta->type, "SLT") == 0 || strcasecmp(meta->type, "LYRICS") == 0;
}

/**
 * 统一元数据回调（库只提供这一个通道，封面和歌词都从这里分派）
 *
 * 跑在解码任务/heap 解析的上下文里，只做拷贝与解析，不碰 LVGL。
 */
static void on_meta(void *user, const espaudiocore_meta_t *meta)
{
    if (meta == NULL) {
        return;
    }
    if (is_title_meta(meta)) {
        copy_meta_text(s_meta_title, sizeof(s_meta_title), meta);
        s_meta_dirty = true; /* 界面在 ui_timer_cb 里补刷（这里不碰 LVGL） */
        ESP_LOGI(TAG, "曲名（元数据）：%s", s_meta_title);
        return;
    }
    if (is_artist_meta(meta)) {
        copy_meta_text(s_meta_artist, sizeof(s_meta_artist), meta);
        s_meta_dirty = true;
        ESP_LOGI(TAG, "演唱者（元数据）：%s", s_meta_artist);
        return;
    }
    if (is_lyrics_meta(meta)) {
        esp_err_t err = lyrics_set_embedded(meta->data);
        if (err != ESP_OK) {
            ESP_LOGI(TAG, "内嵌歌词未采用（%s）", esp_err_to_name(err));
        }
        return;
    }
    /* 其余（APIC/PIC 等图片帧）交给封面模块，它内部会自己过滤 mime */
    cover_art_on_meta(user, meta);
}

/** 是否已经播到接近结尾（用来区分"放完了"和"文件真的坏了"）
 *
 * FLAC 这类格式在文件末尾读到结束标记时，解码器常抛一个"帧头非法 / 读到 0 字节"
 * 的错误而不是正常的 EOS。如果按解码失败处理，就会弹"解码失败"再白等 5 秒。
 * 只要进度已经落在结尾 1.5 秒（或 1%）之内，就认为这一首是正常放完的。
 */
static bool decode_near_end(void)
{
    const int64_t dur = espaudiocore_get_duration_ms();
    if (dur <= 0) {
        return false; /* 时长都不知道（流式/元数据缺失）：不敢当"放完了"，仍按错误报 */
    }
    int64_t pos = espaudiocore_get_position_ms();
    if (pos < 0) {
        pos = 0;
    }
    int64_t slack = dur / 100; /* 1% 或者 1.5 秒，取大者：短曲子也不至于把开头误判成结尾 */
    if (slack < 1500) {
        slack = 1500;
    }
    return (pos + slack) >= dur;
}

/** 解码任务上下文里的事件回调：只置标志，不碰 UI、不阻塞 */
static void on_player_event(void *user, espaudiocore_event_t ev, const char *msg)
{
    switch (ev) {
    case ESPAUDIOCORE_EVT_STARTED:
        atomic_fetch_add(&s_seek_session, 1);
        atomic_store(&s_seekable, user == NULL);
        break;
    case ESPAUDIOCORE_EVT_STOPPED:
        atomic_store(&s_seekable, false);
        if (s_external && !s_player_stopping) atomic_store(&s_external_finished, true);
        if (user) online_stream_close(user);
        break;
    case ESPAUDIOCORE_EVT_EOS:
        if (user && online_stream_failed(user)) {
            s_error = true;
            break;
        }
        s_eos = true;
        break;
    case ESPAUDIOCORE_EVT_ERROR:
        /* 我们自己调 stop() 时，FLAC/MP3 解码器会以 ABORTED/IO 错误退出，
           这不是文件坏了。若照单收下，切一次歌就记一次"解码失败"，
           连续切歌后 s_fail_streak 攒满 → 提示"全部打不开"并停止，
           正是"连续切歌后持续解码失败"的成因。 */
        /* 除了 stop() 期间的 ERROR，还有一种迟到的：stop() 已经返回、
           解码任务在退出尾段才把 ERROR 抛出来。连按切歌时这类错误一串一串来，
           被当成文件坏 → 弹"解码失败"并 5 秒轮转，正是用户看到的症状。
           所以 stop() 之后再留 800ms 的静默窗，窗内的 ERROR 只记 DEBUG。 */
        if (s_player_stopping || esp_timer_get_time() < s_ignore_err_until_us) {
            ESP_LOGD(TAG, "忽略停止过程中的解码器中断：%s", msg ? msg : "(无描述)");
            break;
        }
        /* FLAC（以及部分 MP3/APE）在文件末尾会以解码错误的形式收场，其实已经放完 */
        if (decode_near_end()) {
            ESP_LOGI(TAG, "结尾处解码器报错（%s），按播放完成处理", msg ? msg : "(无描述)");
            s_eos = true;
            break;
        }
        ESP_LOGE(TAG, "解码错误：%s ram=%u largest=%u stack=%u", msg ? msg : "(无描述)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)uxTaskGetStackHighWaterMark(NULL));
        s_error = true;
        break;
    default:
        break;
    }
}

/** 把毫秒格式化成 m:ss（LVGL 标签只显示分钟:秒） */
static void format_time(int64_t ms, char *out, size_t out_len)
{
    if (ms < 0) {
        ms = 0;
    }
    int total_s = (int)(ms / 1000);
    snprintf(out, out_len, "%d:%02d", total_s / 60, total_s % 60);
}

/* ================= 播放顺序 / 随机播放 ================= */

/** xorshift32：确定性、够快、不占内存，洗牌够用 */
static uint32_t xs32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    if (x == 0) {
        x = 0x9e3779b9u; /* 0 会让序列退化成固定顺序 */
    }
    *state = x;
    return x;
}

/** 生成第 block 块的排列：以 (块号 ^ 盐) 为种子做 Fisher-Yates */
static void shuffle_build(uint32_t block)
{
    if (s_count <= 0) {
        return;
    }
    uint32_t cnt = (uint32_t)s_count;
    uint32_t seed = (block * 0x9e3779b9u) ^ s_shuffle_salt;
    if (seed == 0) {
        seed = 0x9e3779b9u;
    }
    for (uint32_t i = 0; i < cnt; i++) {
        s_library->permutation[i] = (uint16_t)i;
    }
    for (uint32_t i = cnt - 1; i > 0; i--) {
        uint32_t j = xs32(&seed) % (i + 1);
        uint16_t t = s_library->permutation[i];
        s_library->permutation[i] = s_library->permutation[j];
        s_library->permutation[j] = t;
    }
    s_perm_block = block;
}

/** 逻辑位置 → 曲目下标（跨块时按需重洗，O(N) 只在跨块发生） */
static int shuffle_index_at(uint64_t pos)
{
    if (s_count <= 0) {
        return -1;
    }
    uint32_t cnt = (uint32_t)s_count;
    uint32_t block = (uint32_t)(pos / cnt);
    uint32_t off = (uint32_t)(pos % cnt);
    if (block != s_perm_block) {
        shuffle_build(block);
    }
    return s_library->permutation[off];
}

/** 把当前逻辑位置挪到"指定曲目在牌里的位置"（用户手动点歌时用） */
static void shuffle_sync_to(int idx)
{
    if (s_count <= 0 || idx < 0) {
        return;
    }
    uint32_t cnt = (uint32_t)s_count;
    uint32_t block = (uint32_t)(s_shuffle_pos / cnt);
    if (block != s_perm_block) {
        shuffle_build(block);
    }
    for (uint32_t i = 0; i < cnt; i++) {
        if (s_library->permutation[i] == (uint16_t)idx) {
            s_shuffle_pos = (uint64_t)block * cnt + i;
            return;
        }
    }
}

/** 重新开始一轮随机：换盐 + 换个随机块起点，再对齐到当前曲目 */
static void shuffle_restart(void)
{
    s_shuffle_salt = esp_random();
    s_perm_block = UINT32_MAX;
    if (s_count > 0) {
        /* 随机落在一块随机的块上，避免每次开机都是同一批牌 */
        uint64_t pos = ((uint64_t)(esp_random() % 100000u)) * (uint64_t)s_count;
        s_shuffle_pos = pos;
        if (s_cur >= 0) {
            shuffle_sync_to(s_cur);
        }
    }
}

/* ---------------- 播放列表 ---------------- */

/** 曲目下标在播放列表里的位置；不在表里返回 -1 */
static int playlist_pos_of(int track_idx)
{
    return track_idx >= 0 && track_idx < s_count ? track_at(track_idx)->position : -1;
}

static void playlist_push(int index)
{
    track_at(index)->position = s_playlist_len;
    s_library->playlist[s_playlist_len++] = (uint16_t)index;
}

/** 播放列表复位成"全部曲目按扫描顺序"（扫库后调用） */
static void playlist_reset_all(void)
{
    s_playlist_len = 0;
    for (int i = 0; i < s_count && i < MUSIC_MAX_TRACKS; i++) {
        playlist_push(i);
    }
    s_playlist_pos = 0;
}

/** 把当前曲目在播放列表里的位置对齐（起播/点歌后调用） */
static void playlist_sync_to(int track_idx)
{
    const int pos = playlist_pos_of(track_idx);
    s_playlist_pos = (pos >= 0) ? pos : 0;
}

/* 播放列表存卡上：一行一首完整路径。
   存路径而不是下标，是因为扫描顺序会变（FAT 目录项顺序、增删文件），
   下标一失效整张表就指向别的歌了。 */
#define PLAYLIST_FILE CONFIG_MUSIC_DIR "/.playlist.txt"

/** 把播放列表写回卡上（增删后调用；空表也会写成一个空文件） */
static esp_err_t write_paths(const char *file_path, const uint16_t *order, int count)
{
    if (!file_path) return ESP_ERR_INVALID_ARG;
    if (s_incomplete) return ESP_ERR_NOT_FINISHED;
    FILE *file = fopen(file_path, "w");
    if (!file) return ESP_FAIL;
    char *buffer = heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buffer) setvbuf(file, buffer, _IOFBF, 8192);
    esp_err_t result = ESP_OK;
    for (int pos = 0; pos < count; ++pos) {
        const char *path = track_at(order ? order[pos] : pos)->path;
        if (fputs(path, file) == EOF || fputc('\n', file) == EOF) {
            result = ESP_FAIL;
            break;
        }
    }
    if (fclose(file) != 0) result = ESP_FAIL;
    heap_caps_free(buffer);
    if (result != ESP_OK) ESP_LOGW(TAG, "写入歌单失败：%s", file_path);
    return result;
}

static esp_err_t playlist_save(void)
{
    return write_paths(PLAYLIST_FILE, s_library->playlist, s_playlist_len);
}

/** 从卡上读回播放列表
 *
 * @return true 表示文件存在（此时以文件为准，哪怕读出来是空表——
 *         用户把列表删空是明确意图，不该在下次开机又冒出来）
 */
static bool playlist_load(void)
{
    FILE *f = fopen(PLAYLIST_FILE, "r");
    if (f == NULL) {
        if (errno != ENOENT) s_incomplete = true;
        return false;
    }

    s_playlist_len = 0;
    s_playlist_pos = 0;

    char line[MUSIC_PATH_LEN + 2];
    int lost = 0;
    while (fgets(line, sizeof(line), f) != NULL) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' ||
                           line[len - 1] == ' ' || line[len - 1] == '\t')) {
            line[--len] = '\0';
        }
        if (len == 0) {
            continue;
        }
        if (s_playlist_len >= MUSIC_MAX_TRACKS) {
            break;
        }

        int found = find_track(line);
        if (found < 0) {
            lost++; /* 文件被删掉/改名了：这条跳过 */
            continue;
        }
        if (playlist_pos_of(found) >= 0) {
            continue; /* 表里已有，去重 */
        }
        playlist_push(found);
    }
    if (ferror(f)) s_incomplete = true;
    fclose(f);

    if (lost > 0) {
        ESP_LOGW(TAG, "播放列表里有 %d 首在卡上找不到了，已跳过", lost);
    }
    ESP_LOGI(TAG, "播放列表已从卡上读回：%d 首（%s）", s_playlist_len, PLAYLIST_FILE);
    return true;
}

/** 顺序模式下的前进后退：在播放列表里环形移动 */
static int playlist_step(int dir)
{
    if (s_playlist_len <= 0) {
        return -1;
    }
    if (s_cur >= 0) {
        const int pos = playlist_pos_of(s_cur);
        s_playlist_pos = (pos >= 0) ? pos : s_playlist_pos;
    }
    s_playlist_pos = (s_playlist_pos + dir + s_playlist_len) % s_playlist_len;
    return (int)s_library->playlist[s_playlist_pos];
}

/** 顺序/单曲模式下的前进后退：在播放列表里环形±1 */
static int order_seq_step(int dir)
{
    if (s_count <= 0) {
        return -1;
    }
    return playlist_step(dir);
}

/** 按当前模式取"下一首/上一首"的下标；随机模式走逻辑位置 */
static int order_step(int dir)
{
    if (s_count <= 0) {
        return -1;
    }
    if (s_order != MUSIC_ORDER_SHUFFLE) {
        return order_seq_step(dir);
    }
    if (dir > 0) {
        s_shuffle_pos++;
    } else if (s_shuffle_pos > 0) {
        s_shuffle_pos--;
    } else {
        s_shuffle_pos = (uint64_t)s_count - 1; /* 已在最前：回退到上一块的最后 */
    }
    return shuffle_index_at(s_shuffle_pos);
}

const char *music_player_order_name(music_order_t order)
{
    switch (order) {
    case MUSIC_ORDER_LOOP_ONE:
        return "单曲循环";
    case MUSIC_ORDER_SHUFFLE:
        return "随机播放";
    default:
        return "顺序播放";
    }
}

music_order_t music_player_order(void)
{
    return s_order;
}

void music_player_set_order(music_order_t order)
{
    if (order != MUSIC_ORDER_SEQ && order != MUSIC_ORDER_LOOP_ONE &&
        order != MUSIC_ORDER_SHUFFLE) {
        order = MUSIC_ORDER_SEQ;
    }
    const bool entering_shuffle = (order == MUSIC_ORDER_SHUFFLE) && (s_order != order);
    s_order = order;
    if (entering_shuffle) {
        shuffle_restart();
    }
    ESP_LOGI(TAG, "播放顺序：%s", music_player_order_name(s_order));

    nvs_handle_t nvs;
    if (nvs_open(ORDER_NVS_NS, NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_set_u8(nvs, ORDER_NVS_KEY, (uint8_t)s_order);
        nvs_commit(nvs);
        nvs_close(nvs);
    }
}

music_order_t music_player_cycle_order(void)
{
    music_order_t next;
    switch (s_order) {
    case MUSIC_ORDER_SEQ:
        next = MUSIC_ORDER_LOOP_ONE;
        break;
    case MUSIC_ORDER_LOOP_ONE:
        next = MUSIC_ORDER_SHUFFLE;
        break;
    default:
        next = MUSIC_ORDER_SEQ;
        break;
    }
    music_player_set_order(next);
    return next;
}

/** 登记一次"要显示提示条"的请求（任何上下文都可以调，不拿锁） */
static void post_toast(const char *text, uint32_t auto_hide_ms)
{
    if (text == NULL) {
        return;
    }
    size_t n = 0;
    while (text[n] != '\0' && n + 1 < sizeof(s_toast_text)) {
        s_toast_text[n] = text[n];
        n++;
    }
    s_toast_text[n] = '\0';
    s_toast_hide_ms = auto_hide_ms;
    s_toast_pending = true;
}

/** 登记一次"把提示条收起来"的请求（任何上下文都可以调，不拿锁） */
static void post_toast_hide(void)
{
    s_toast_hide_pending = true;
}

void music_player_test_toast(const char *text)
{
    post_toast(text, 1500);
}

/**
 * 报一次"这首放不了"：顶部提示 + 排一次 5 秒后的自动下一首
 *
 * 只在控制上下文里调（起播失败、解码失败），**不碰 LVGL 锁**：
 * 开机自动播放时 main 正持着那把非递归互斥量，再拿一次会直接断言重启。
 *
 * @param reason 日志用的原因
 */
static void report_playback_failure(const char *reason)
{
    if (s_external) {
        s_skip_pending = false;
        post_toast("在线播放失败，请重新点歌", 4000);
        return;
    }
    char text[96];
    s_fail_streak++;
    if (s_count <= 0) {
        /* 一条可播的都没扫到：没有"下一首"可跳，别排 5 秒定时器空转 */
        s_skip_pending = false;
        snprintf(text, sizeof(text), "没有找到可播放的音乐");
    } else if (s_fail_streak >= s_count) {
        /* 全盘都打不开：别再转圈了，否则用户看到的是每 5 秒闪一次的提示 */
        s_skip_pending = false;
        snprintf(text, sizeof(text), "全部 %d 首都打不开，先停下", s_count);
    } else {
        s_skip_pending = true;
        s_skip_at_ms = lv_tick_get() + MUSIC_SKIP_DELAY_MS;
        snprintf(text, sizeof(text), "解码失败，%d 秒后播放下一首", MUSIC_SKIP_DELAY_MS / 1000);
    }
    ESP_LOGW(TAG, "%s → %s", reason != NULL ? reason : "解码失败", text);

    /* 常驻到真正跳歌那一刻（ui_timer_cb 里收起），避免提示刚出来就被 4 秒定时器收走 */
    post_toast(text, 0);
}

/** LVGL 定时器：把播放器的状态推给界面，并处理"播完自动下一首" */
static void ui_timer_cb(lv_timer_t *t)
{
    (void)t;

    /* 提示条的待办先处理：本函数在 LVGL 任务里跑，天然持锁，可以直接调 UI API */
    if (s_meta_dirty) {
        s_meta_dirty = false;
        apply_track_info(); /* 解码器刚读出歌名/演唱者：把顶部信息补上 */
    }
    if (s_toast_hide_pending) {
        s_toast_hide_pending = false;
        player_ui_hide_toast();
    }
    if (s_toast_pending) {
        s_toast_pending = false;
        player_ui_show_toast(s_toast_text, s_toast_hide_ms);
    }

    /* 排好的"跳下一首"优先处理：这是解码失败后的等待期，界面先别更新 */
    if (s_skip_pending) {
        if ((int32_t)(lv_tick_get() - s_skip_at_ms) >= 0) {
            s_skip_pending = false;
            player_ui_hide_toast();
            post_cmd(MUSIC_CMD_NEXT);
        }
        return;
    }

    /* 放完一首：立刻排下一首。不看"解码任务是否还活着"——FLAC 收尾时任务
       常常还要再转一会儿才退出，等它会让歌与歌之间空出一段静音。 */
    if (s_eos) {
        s_eos = false;
        /* 我们主动 stop() 时，解码器退出前也可能补一个 EOS —— 那不是"放完了" */
        if (s_player_stopping || esp_timer_get_time() < s_ignore_err_until_us) {
            return;
        }
        s_error = false;
        s_fail_streak = 0; /* 这一首完整放完了，失败计数清零 */
        /* 在线曲目：播完等待用户手动切歌或重播 */
        if (s_external) {
            ESP_LOGI(TAG, "在线曲目播放结束，停在原地（不自动切歌）");
            player_ui_set_playing(false);
            player_ui_set_progress(0);
            return;
        }
        if (s_order == MUSIC_ORDER_LOOP_ONE && s_cur >= 0) {
            ESP_LOGI(TAG, "单曲循环，重放这一首（%d/%d）", s_cur + 1, s_count);
            music_player_post_play(s_cur);
        } else {
            ESP_LOGI(TAG, "播放完成，按%s继续（%d/%d）", music_player_order_name(s_order),
                     s_cur + 1, s_count);
            post_cmd(MUSIC_CMD_NEXT);
        }
        return;
    }

    if (s_error) {
        s_error = false;
        s_eos = false;
        /* 解码器自己报错（数据损坏、格式不支持）：同样给提示 + 5 秒后跳下一首 */
        report_playback_failure("当前曲目解码失败");
        return;
    }

    if (!espaudiocore_is_running()) {
        return;
    }

    /* 封面兜底：内嵌封面可能是 PNG/超大图/根本没打标签，
       等够时间还空着就落"同目录封面 → 内置占位图"，保证背景不留空。 */
    if (!s_fallback_requested && !cover_art_has_cover() &&
        (uint32_t)(lv_tick_get() - s_play_start_ms) >= MUSIC_COVER_FALLBACK_MS) {
        s_fallback_requested = true;
        cover_art_fallback();
    }

    /* 起播后才知道真实采样率：DAC 的 ASP 采样率要跟着改，否则音调不对 */
    uint32_t rate = 0;
    uint8_t ch = 0;
    uint8_t bits = 0;
    if (espaudiocore_get_format(&rate, &ch, &bits) == ESP_OK && rate != 0) {
        if (rate != s_rate || bits != s_bits || ch != s_ch) {
            s_rate = rate;
            s_bits = bits;
            s_ch = ch;
            s_info_dirty = true;
        }
        if (rate != s_dac_rate) {
            esp_err_t dac_err = audio_out_set_sample_rate(rate);
            if (dac_err == ESP_OK) {
                s_dac_rate = rate;
                ESP_LOGI(TAG, "DAC 采样率同步为 %u Hz（%u 声道 / %u bit，输出 32bit slot）",
                         (unsigned)rate, ch, bits);
            } else if (!s_rate_skip_done) {
                /* 超过 96 kHz 之类的极端采样率：I2S 时钟配不出来。
                   这里只跳过这一首（不算"解码失败"、不清失败计数），
                   否则连续几首高采样率文件会把 s_fail_streak 攒成"全部打不开"。 */
                s_rate_skip_done = true;
                ESP_LOGW(TAG, "采样率 %u Hz 超出 I2S 支持范围（%s），跳过这首",
                         (unsigned)rate, esp_err_to_name(dac_err));
                post_toast("采样率不支持，跳过这首", 0);
                post_cmd(MUSIC_CMD_NEXT);
                return;
            }
        }
    }
    if (s_info_dirty) {
        s_info_dirty = false;
        apply_track_info();
    }

    int64_t pos = espaudiocore_get_position_ms();
    int64_t dur = music_player_duration_ms();
    char cur[16];
    char total[16];
    format_time(pos, cur, sizeof(cur));
    format_time(dur, total, sizeof(total));
    player_ui_set_time(cur, total);

    if (dur > 0) {
        int pct = (int)((pos * 100) / dur);
        if (pct < 0) {
            pct = 0;
        }
        if (pct > 100) {
            pct = 100;
        }
        player_ui_set_progress((uint8_t)pct);
    }
    player_ui_set_playing(music_player_is_playing());
}

/** 界面按钮回调（LVGL 上下文，持锁）：只投递命令，立刻返回 */
void music_player_remote_key(bool play, int skip)
{
    post_cmd(skip > 0 ? MUSIC_CMD_NEXT : skip < 0 ? MUSIC_CMD_PREV :
             play ? MUSIC_CMD_REMOTE_PLAY : MUSIC_CMD_REMOTE_PAUSE);
}

static void ui_action_cb(player_ui_action_t act)
{
    switch (act) {
    case PLAYER_UI_ACT_PLAY_PAUSE:
        post_cmd(MUSIC_CMD_PLAY_PAUSE);
        break;
    case PLAYER_UI_ACT_PREV:
        post_cmd(MUSIC_CMD_PREV);
        break;
    case PLAYER_UI_ACT_NEXT:
        post_cmd(MUSIC_CMD_NEXT);
        break;
    case PLAYER_UI_ACT_ORDER: {
        /* 点左下角图标：顺序 → 单曲 → 随机 → 顺序，顺手把图标和提示刷掉 */
        music_order_t o = music_player_cycle_order();
        player_ui_set_order((int)o);
        char text[48];
        snprintf(text, sizeof(text), "播放顺序：%s", music_player_order_name(o));
        post_toast(text, 1500);
        break;
    }
    default:
        break;
    }
}

/** 播放控制任务：所有会阻塞的播放操作都在这里串行执行 */
static void music_cmd_task(void *arg)
{
    (void)arg;
    music_cmd_msg_t msg;
    for (;;) {
        if (xQueueReceive(s_cmd_q, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        /* 连点时把攒下的命令合并成最后一条：它们最终都落到"再切一首"，
           逐条执行只会反复 stop()/begin()，把解码器拖进中断风暴。 */
        music_cmd_msg_t newer;
        int merged = 0;
        while (msg.cmd != MUSIC_CMD_SEEK && merged < MUSIC_CMD_QUEUE_LEN &&
               xQueuePeek(s_cmd_q, &newer, 0) == pdTRUE && newer.cmd != MUSIC_CMD_SEEK &&
               xQueueReceive(s_cmd_q, &newer, 0) == pdTRUE) {
            if (msg.stream) online_stream_close(msg.stream);
            if (msg.cmd == MUSIC_CMD_PLAY_PATH) atomic_store(&s_stream_starting, false);
            msg = newer;
            merged++;
        }
        if (merged > 0) {
            ESP_LOGI(TAG, "合并了 %d 条积压命令，只执行最后一条", merged);
        }
        switch (msg.cmd) {
        case MUSIC_CMD_SEEK: {
            if (msg.session == music_player_seek_session()) {
                esp_err_t status = espaudiocore_seek_ms(msg.arg);
                if (lvgl_port_lock(250)) {
                    atomic_store(&s_seek_pending, false);
                    if (msg.session == music_player_seek_session()) {
                        if (status == ESP_OK) {
                            lyrics_ui_set_position(music_player_position_ms());
                            if (s_ui_timer) lv_timer_ready(s_ui_timer);
                        } else {
                            player_ui_show_toast(status == ESP_ERR_NOT_SUPPORTED ? "该格式不支持跳转" : "跳转失败", 1600);
                        }
                    }
                    lvgl_port_unlock();
                    continue;
                }
            }
            atomic_store(&s_seek_pending, false);
            continue;
        }
        case MUSIC_CMD_STOP:
            s_player_stopping = true;
            if (espaudiocore_is_running()) espaudiocore_stop();
            s_ignore_err_until_us = esp_timer_get_time() + 800000;
            s_eos = s_error = s_skip_pending = s_paused = false;
            if (s_external) atomic_store(&s_external_finished, true);
            s_player_stopping = false;
            ESP_LOGI(TAG, "定时停止：running=%d", espaudiocore_is_running());
            break;
        case MUSIC_CMD_PLAY_PAUSE:
            music_player_toggle_pause();
            break;
        case MUSIC_CMD_REMOTE_PLAY:
            if (!music_player_is_playing()) music_player_toggle_pause();
            break;
        case MUSIC_CMD_REMOTE_PAUSE:
            if (music_player_is_playing()) music_player_toggle_pause();
            break;
        case MUSIC_CMD_PREV:
            music_player_prev();
            break;
        case MUSIC_CMD_NEXT:
            music_player_next();
            break;
        case MUSIC_CMD_PLAY_INDEX:
            ESP_LOGI(TAG, "命令任务收到 PLAY_INDEX arg=%d", msg.arg);
            music_player_play(msg.arg);
            break;
        case MUSIC_CMD_PLAY_PATH:
            ESP_LOGI(TAG, "命令任务收到 PLAY_PATH：%s", msg.path);
            if (play_external(msg.path, msg.title, msg.artist, msg.stream, msg.arg) != ESP_OK) {
                atomic_store(&s_external_finished, true);
                if (msg.stream) online_stream_close(msg.stream);
            }
            atomic_store(&s_stream_starting, false);
            break;
        }
        /* 图标立刻按真实状态回写：以前要等 400ms 的界面节拍，
           点下去到图标变化有 0~400ms 的随机延迟，就是"切换延时不稳定"的根因。 */
        if (lvgl_port_lock(200)) {
            player_ui_set_playing(music_player_is_playing());
            if (msg.cmd == MUSIC_CMD_STOP) {
                player_ui_set_progress(0);
                player_ui_set_time("0:00", "0:00");
                player_ui_show_toast("已定时停止播放", 2500);
            }
            lvgl_port_unlock();
        }
    }
}

static esp_err_t scan_library(void)
{
    if (!s_library) {
        s_library = heap_caps_calloc(1, sizeof(*s_library), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_library) {
            s_incomplete = true;
            return ESP_ERR_NO_MEM;
        }
    }
    char previous[MUSIC_PATH_LEN] = {0};
    if (s_cur >= 0 && s_cur < s_count) build_track_path(s_cur, previous, sizeof(previous));
    s_count = s_folder_count = 0;
    s_incomplete = false;
    s_library->root_count = 0;
    s_perm_block = UINT32_MAX;
    memset(s_library->buckets, 0xff, sizeof(s_library->buckets));
    bool more = scan_dir(CONFIG_MUSIC_DIR, -1);
    for (int folder = 0; more && folder < s_folder_count; ++folder) {
        char dir[MUSIC_PATH_LEN] = CONFIG_MUSIC_DIR "/";
        strlcat(dir, s_library->folders[folder].name, sizeof(dir));
        more = scan_dir(dir, folder);
    }
    size_t used = (s_count + TRACK_BLOCK_SIZE - 1) / TRACK_BLOCK_SIZE;
    for (size_t block = used; block < sizeof(s_library->blocks) / sizeof(s_library->blocks[0]); ++block) {
        heap_caps_free(s_library->blocks[block]);
        s_library->blocks[block] = NULL;
    }
    s_cur = previous[0] ? find_track(previous) : -1;
    if (!playlist_load()) playlist_reset_all();
    if (s_cur >= 0) playlist_sync_to(s_cur);
    if (s_order == MUSIC_ORDER_SHUFFLE) shuffle_restart();
    ESP_LOGI(TAG, "%s 下找到 %d 首可播放曲目（%d 个子目录），队列 %d", CONFIG_MUSIC_DIR,
             s_count, s_folder_count, s_playlist_len);
    if (s_incomplete) ESP_LOGW(TAG, "曲库未完整载入，请检查存储、路径长度和容量限制");
    return s_incomplete ? ESP_ERR_NOT_FINISHED : ESP_OK;
}

bool music_player_library_incomplete(void)
{
    return s_incomplete;
}

esp_err_t music_player_rescan(void)
{
    ESP_LOGI(TAG, "重新扫描曲库…");
    esp_err_t result = scan_library();
    s_fail_streak = 0;
    return result;
}

esp_err_t music_player_build_path(int idx, char *out, size_t out_len)
{
    if (idx < 0 || idx >= s_count || out == NULL || out_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(track_at(idx)->path) >= out_len) return ESP_ERR_INVALID_ARG;
    build_track_path(idx, out, out_len);
    return ESP_OK;
}

esp_err_t music_player_write_playlist(const char *file_path)
{
    return write_paths(file_path, NULL, s_count);
}

void music_player_prepare_library(void)
{
    scan_library();
}

esp_err_t music_player_init(void)
{
    local_eq_init();
    s_fail_streak = 0;   /* 重新扫过一遍，失败计数从头开始 */

    player_ui_set_action_cb(ui_action_cb);

    /* 恢复上次的播放顺序（顺序/单曲/随机），并同步到左下角图标 */
    uint8_t saved_order = (uint8_t)MUSIC_ORDER_SEQ;
    nvs_handle_t nvs;
    if (nvs_open(ORDER_NVS_NS, NVS_READONLY, &nvs) == ESP_OK) {
        nvs_get_u8(nvs, ORDER_NVS_KEY, &saved_order);
        nvs_close(nvs);
    }
    if (saved_order > (uint8_t)MUSIC_ORDER_SHUFFLE) {
        saved_order = (uint8_t)MUSIC_ORDER_SEQ;
    }
    s_order = (music_order_t)saved_order;
    if (s_order == MUSIC_ORDER_SHUFFLE) {
        shuffle_restart();
    }
    player_ui_set_order((int)s_order);
    ESP_LOGI(TAG, "播放顺序：%s", music_player_order_name(s_order));

    if (s_cmd_q == NULL) {
        /* 队列元素是"命令 + 参数"结构体：这里必须用 sizeof(music_cmd_msg_t)。
       之前写成 sizeof(music_cmd_t)（只有 4 字节），参数被截掉 → 不管点第几首，
       命令任务收到的 arg 永远是 0，于是每次都从第 0 首开始播。 */
        s_cmd_q = xQueueCreate(MUSIC_CMD_QUEUE_LEN, sizeof(music_cmd_msg_t));
        if (s_cmd_q == NULL) {
            ESP_LOGE(TAG, "命令队列创建失败，按钮将不可用");
        } else if (xTaskCreatePinnedToCore(music_cmd_task, "music_cmd", MUSIC_CMD_TASK_STACK, NULL,
                                           MUSIC_CMD_TASK_PRIO, &s_cmd_task,
                                           MUSIC_CMD_TASK_CORE) != pdPASS) {
            ESP_LOGE(TAG, "控制任务创建失败，按钮将不可用");
        }
    }

    if (s_ui_timer == NULL) {
        s_ui_timer = lv_timer_create(ui_timer_cb, MUSIC_UI_PERIOD_MS, NULL);
    }
    return s_count > 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

int music_player_track_count(void)
{
    return s_count;
}

const char *music_player_track_name(int idx)
{
    if (idx < 0 || idx >= s_count) {
        return NULL;
    }
    const track_entry_t *track = track_at(idx);
    return track->path + track->name_offset;
}

/** 从文件名取扩展名（不含点），返回大写的形式；认不出的原样大写返回 */
static void format_name(const char *name, char *out, size_t out_len)
{
    const char *dot = strrchr(name, '.');
    if (dot == NULL || dot[1] == '\0') {
        snprintf(out, out_len, "AUDIO");
        return;
    }
    size_t i = 0;
    for (const char *p = dot + 1; *p != '\0' && i + 1 < out_len; p++, i++) {
        char c = *p;
        if (c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        }
        out[i] = c;
    }
    out[i] = '\0';
}

/** 当前曲目的信息两行：歌名（去扩展名）+ "格式 · 采样率 · 位深"
 *
 * 采样率/位深要等解码器打开后才有（espaudiocore_get_format），所以起播时先只显示格式。
 * 只在 LVGL 上下文（ui_timer_cb）里调用。 */
static void apply_track_info(void)
{
    /* 三行各管一件事：歌名 / 演唱者 / 文件信息（格式 | 采样率 | 位深）。
       演唱者没标签就留空，文件信息永远有（读不到采样率时显示"读取中…"）。 */
    static char artist[MUSIC_ARTIST_LEN];
    static char info[64];

    if (s_external) {
        /* 在线歌曲：歌名/歌手来自接口；格式标 ONLINE（真实采样率还是从解码器读） */
        snprintf(artist, sizeof(artist), "%s", s_ext_artist);
        if (s_rate != 0) {
            snprintf(info, sizeof(info), "ONLINE | %u.%u kHz | %u bit", (unsigned)(s_rate / 1000),
                     (unsigned)((s_rate % 1000) / 100), (unsigned)s_bits);
        } else {
            snprintf(info, sizeof(info), "ONLINE | 读取中…");
        }
        player_ui_set_track_info(s_ext_title, artist, info);
        return;
    }

    if (s_cur < 0 || s_cur >= s_count) {
        player_ui_set_track_info("", "", "");
        return;
    }

    /* 歌名：优先元数据标题，没有才用文件名去扩展名 */
    static char title[MUSIC_PATH_LEN];
    if (s_meta_title[0] != '\0') {
        snprintf(title, sizeof(title), "%s", s_meta_title);
    } else {
        snprintf(title, sizeof(title), "%s", music_player_track_name(s_cur));
        char *dot = strrchr(title, '.');
        if (dot != NULL) {
            *dot = '\0';
        }
    }

    snprintf(artist, sizeof(artist), "%s", s_meta_artist);

    char fmt[12];
    format_name(music_player_track_name(s_cur), fmt, sizeof(fmt));
    if (s_rate != 0) {
        /* 48.0 kHz 这种写法：整数部分和一位小数分开算，避免浮点 printf 拉进 libc 软浮点 */
        snprintf(info, sizeof(info), "%s | %u.%u kHz | %u bit", fmt, (unsigned)(s_rate / 1000),
                 (unsigned)((s_rate % 1000) / 100), (unsigned)s_bits);
    } else {
        snprintf(info, sizeof(info), "%s | 读取中…", fmt);
    }

    player_ui_set_track_info(title, artist, info);
}

const char *music_player_meta_title(void)
{
    return s_external ? s_ext_title : s_meta_title;
}

const char *music_player_meta_artist(void)
{
    return s_external ? s_ext_artist : s_meta_artist;
}

int music_player_current(void)
{
    return s_cur;
}

int music_player_folder_count(void)
{
    return s_folder_count;
}

const char *music_player_folder_name(int idx)
{
    if (idx < 0 || idx >= s_folder_count) {
        return NULL;
    }
    return s_library->folders[idx].name;
}

int music_player_track_folder(int idx)
{
    if (idx < 0 || idx >= s_count) {
        return -1;
    }
    return track_at(idx)->folder;
}

int music_player_folder_track_count(int folder)
{
    if (!s_library) return 0;
    if (folder == -1) return s_library->root_count;
    return folder >= 0 && folder < s_folder_count ? s_library->folders[folder].count : 0;
}

void music_player_post_play(int idx)
{
    ESP_LOGI(TAG, "投递 PLAY_INDEX arg=%d", idx);
    /* 用户主动点歌 = 一次新的重试：清掉之前累加的失败计数，
       否则连续坏歌之后再点一首好的也会立刻被"全部打不开"拦下 */
    s_fail_streak = 0;
    post_cmd_arg(MUSIC_CMD_PLAY_INDEX, idx);
}

/** 投递"播这个文件"（异步，界面线程安全） */
void music_player_post_play_path(const char *path, const char *title, const char *artist)
{
    music_player_post_stream(NULL, path, title, artist, 0);
}

esp_err_t music_player_play(int idx)
{
    if (idx < 0 || idx >= s_count) {
        return ESP_ERR_INVALID_ARG;
    }
    i2s_chan_handle_t tx = audio_out_get_i2s();
    if (tx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    /* 单会话库：新开一首前必须先停掉旧的（stop 会阻塞到解码任务退出） */
    if (espaudiocore_is_running()) {
        s_player_stopping = true;
        espaudiocore_stop();
        s_ignore_err_until_us = esp_timer_get_time() + 800 * 1000;  /* 迟到 ERROR 的静默窗 */
        s_player_stopping = false;
    }
    /* 停止过程中解码器可能把"中断"报成 ERROR，这里清掉，别让它算到下一首头上 */
    s_eos = false;
    s_error = false;
    /* 封面换人：先把旧图撤掉，新封面的元数据会在 begin 之后由解码任务回调送来 */
    cover_art_clear();
    /* 歌名/演唱者也是"换人"：先清空，新曲目的标签读出来后再由 on_meta 填 */
    s_meta_title[0] = '\0';
    s_meta_artist[0] = '\0';
    s_paused = false;
    s_rate_skip_done = false;

    char path[MUSIC_PATH_LEN];
    build_track_path(idx, path, sizeof(path));
    ESP_LOGI(TAG, "play(idx=%d) → %s", idx, path);

    /* 先把"当前曲目"推进到这一首：以前只在 begin 成功后才改 s_cur，
       于是碰到打不开的文件时 next 永远算出同一个下标 → 卡在同一首上，
       表现为"无法跨过有问题的文件"。这里改成"先认领、再尝试"。 */
    s_cur = idx;
    s_external = false;
    playlist_sync_to(idx);   /* 顺序模式靠它决定"下一首"是谁 */
    /* 随机模式下要记住"当前曲目在牌里的位置"，否则下一首会从旧位置算起 */
    if (s_order == MUSIC_ORDER_SHUFFLE) {
        shuffle_sync_to(idx);
    }

    /* 先告诉封面模块当前曲目在哪：内嵌封面缺失时它要靠这个路径去找同目录封面 */
    cover_art_set_track(path);
    s_play_start_ms = lv_tick_get();
    s_fallback_requested = false;

    /* 歌词：同目录同名 .lrc，解析一次就够（只读文件，不碰 LVGL，这里在命令任务里跑正合适） */
    esp_err_t lyr = lyrics_load(path);
    if (lyr != ESP_OK) {
        ESP_LOGI(TAG, "本曲没有可用歌词（%s）", esp_err_to_name(lyr));
    }

    espaudiocore_cfg_t cfg = {
        /* 0 = 用解码器表里的推荐栈（MP3/FLAC 8KB，Opus 16KB） */
        .task_stack = 12 * 1024, /* 高采样率 FLAC 用 8KB 栈实测会溢出 */
        .task_priority = 0,
        .task_core = 1,
        .io_timeout_ms = 0,
        /* 固定 32bit：CS43131 的 ASP 配的是 32bit/sample，库内部把 16bit 源左移补齐 */
        .output_bits = 32,
        .volume_db = 0.0f,
        .on_event = on_player_event,
        .on_meta = on_meta, /* 统一元数据通道：封面（APIC）+ 内嵌歌词（USLT/SYLT/Lyrics） */
        .on_pcm = NULL,
        .user = NULL,
        .process_pcm = bt_music_local_pcm,
    };

    local_eq_reset_stream();
    int dec_err = 0;
    esp_err_t err = espaudiocore_begin(path, tx, &cfg, &dec_err);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "起播失败 %s：%s（解码器原生码 %d）", path, esp_err_to_name(err), dec_err);
        /* 打不开/格式不支持：顶部提示 + 5 秒后自动跳下一首，让坏文件不会堵住播放 */
        report_playback_failure("起播失败");
        return err;
    }

    s_fail_streak = 0;
    s_skip_pending = false;
    /* 起来了就把上一次的失败提示收掉（交给 LVGL 任务去关，这里不拿锁） */
    post_toast_hide();
    s_dac_rate = 0; /* 让 UI 定时器在下一拍重新同步 DAC 采样率 */
    s_rate = 0;
    s_bits = 0;
    s_ch = 0;
    s_info_dirty = true; /* 先把歌名和格式显示出来，采样率等解码器打开后再补 */
    ESP_LOGI(TAG, "开始播放 [%d] %s", idx, music_player_track_name(idx));
    return ESP_OK;
}

esp_err_t music_player_play_path(const char *path, const char *title, const char *artist)
{
    return play_external(path, title, artist, NULL, 0);
}

static esp_err_t play_external(const char *path, const char *title, const char *artist,
                               online_stream_t *stream, int duration_ms)
{
    if (path == NULL || path[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    i2s_chan_handle_t tx = audio_out_get_i2s();
    if (tx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    /* 单会话库：先停旧的（阻塞到解码任务退出），这一步在命令任务里跑 */
    if (espaudiocore_is_running()) {
        s_player_stopping = true;
        espaudiocore_stop();
        s_ignore_err_until_us = esp_timer_get_time() + 800 * 1000;  /* 迟到 ERROR 的静默窗 */
        s_player_stopping = false;
    }
    cover_art_clear();
    s_eos = false;
    s_error = false;
    s_paused = false;
    s_rate_skip_done = false;

    s_cur = -1; /* 不在本地列表里 */
    s_external = true;
    atomic_store(&s_external_finished, false);
    s_external_duration = duration_ms;
    s_skip_pending = false;
    /* 在线曲目：歌名/歌手来自接口，就不再等（也不会用上）文件标签 */
    s_meta_title[0] = '\0';
    s_meta_artist[0] = '\0';
    snprintf(s_ext_title, sizeof(s_ext_title), "%s", (title != NULL) ? title : "在线歌曲");
    snprintf(s_ext_artist, sizeof(s_ext_artist), "%s", (artist != NULL) ? artist : "");

    ESP_LOGI(TAG, "play_external → %s", path);

    cover_art_set_track(path);
    s_play_start_ms = lv_tick_get();
    s_fallback_requested = false;

    esp_err_t lyr = lyrics_load(path);
    if (lyr != ESP_OK) {
        ESP_LOGI(TAG, "本曲没有可用歌词（%s）", esp_err_to_name(lyr));
    }

    espaudiocore_cfg_t cfg = {
        .task_stack = 0,
        .task_priority = 0,
        .task_core = 1,
        .io_timeout_ms = 0,
        .output_bits = 32,
        .volume_db = 0.0f,
        .on_event = on_player_event,
        .on_meta = on_meta,
        .on_pcm = NULL,
        .user = NULL,
        .process_pcm = bt_music_local_pcm,
    };

    int dec_err = 0;
    local_eq_reset_stream();
    cfg.user = stream;
    cfg.stream_pending = stream ? online_stream_pending : NULL;
    esp_err_t err = stream ? espaudiocore_begin_stream(online_stream_buffer(stream), online_stream_format(path),
                                                       tx, &cfg, &dec_err)
                           : espaudiocore_begin(path, tx, &cfg, &dec_err);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "在线曲目起播失败 %s：%s（解码器原生码 %d）", path, esp_err_to_name(err), dec_err);
        report_playback_failure("起播失败");
        return err;
    }

    s_dac_rate = 0;
    s_rate = 0;
    s_bits = 0;
    s_ch = 0;
    s_info_dirty = true;

    ESP_LOGI(TAG, "开始播放在线曲目：%s", s_ext_title);
    /* 不在这里动界面：本函数跑在命令任务里，图标由 music_cmd_task 执行完统一回写 */
    return ESP_OK;
}

esp_err_t music_player_toggle_pause(void)
{
    if (!espaudiocore_is_running()) {
        /* 没有播放也没关系：从当前曲目（或第一首）重新起播 */
        return music_player_play(s_cur < 0 ? 0 : s_cur);
    }
    if (s_paused) {
        esp_err_t err = espaudiocore_resume();
        if (err == ESP_OK) {
            s_paused = false;
            s_rate_skip_done = false;
        }
        return err;
    }
    esp_err_t err = espaudiocore_pause();
    if (err == ESP_OK) {
        s_paused = true;
    }
    return err;
}

esp_err_t music_player_next(void)
{
    const int idx = order_step(+1);
    if (idx < 0) {
        return ESP_ERR_INVALID_STATE;
    }
    return music_player_play(idx);
}

esp_err_t music_player_prev(void)
{
    const int idx = order_step(-1);
    if (idx < 0) {
        return ESP_ERR_INVALID_STATE;
    }
    return music_player_play(idx);
}

/* ---------------- 播放列表（对外） ---------------- */

int music_player_playlist_count(void)
{
    return s_playlist_len;
}

int music_player_playlist_at(int pos)
{
    if (pos < 0 || pos >= s_playlist_len) {
        return -1;
    }
    return (int)s_library->playlist[pos];
}

int music_player_playlist_pos_of(int track_idx)
{
    return playlist_pos_of(track_idx);
}

esp_err_t music_player_playlist_append(const int *idx, int n)
{
    if (!s_library || s_incomplete) return ESP_ERR_INVALID_STATE;
    if (idx == NULL || n <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    int added = 0;
    for (int i = 0; i < n && s_playlist_len < MUSIC_MAX_TRACKS; i++) {
        const int t = idx[i];
        if (t < 0 || t >= s_count) {
            continue;
        }
        if (playlist_pos_of(t) >= 0) {
            continue;   /* 已在列表里：不重复加 */
        }
        playlist_push(t);
        added++;
    }
    ESP_LOGI(TAG, "播放列表：加入 %d 首，现在共 %d 首", added, s_playlist_len);
    return added > 0 ? playlist_save() : ESP_OK;
}

esp_err_t music_player_playlist_clear(void)
{
    if (!s_library || s_incomplete) return ESP_ERR_INVALID_STATE;
    for (int pos = 0; pos < s_playlist_len; ++pos) track_at(s_library->playlist[pos])->position = -1;
    s_playlist_len = 0;
    s_playlist_pos = 0;
    return playlist_save();
}

esp_err_t music_player_playlist_remove(const int *idx, int n)
{
    if (!s_library || s_incomplete) return ESP_ERR_INVALID_STATE;
    if (idx == NULL || n <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int item = 0; item < n; ++item) {
        if (playlist_pos_of(idx[item]) >= 0) track_at(idx[item])->position = -1;
    }
    int kept = 0;
    const int previous_pos = s_playlist_pos;
    for (int pos = 0; pos < s_playlist_len; ++pos) {
        int track = s_library->playlist[pos];
        if (track_at(track)->position < 0) {
            if (pos < previous_pos) s_playlist_pos--;
            continue;
        }
        track_at(track)->position = kept;
        s_library->playlist[kept++] = track;
    }
    int removed = s_playlist_len - kept;
    s_playlist_len = kept;
    if (s_playlist_pos >= s_playlist_len) {
        s_playlist_pos = (s_playlist_len > 0) ? (s_playlist_len - 1) : 0;
    }
    ESP_LOGI(TAG, "播放列表：移除 %d 首，现在共 %d 首", removed, s_playlist_len);
    return removed > 0 ? playlist_save() : ESP_OK;
}

static bool s_net_paused;   /* net_enter 是否暂停过播放 */

void music_player_net_enter(void)
{
    if (s_net_paused) {
        return;
    }
    if (espaudiocore_is_running() && !s_paused) {
        if (espaudiocore_pause() == ESP_OK) {
            s_paused = true;
            s_net_paused = true;
            ESP_LOGI(TAG, "联网请求开始，暂停播放让出内部 RAM");
        }
    }
}

void music_player_net_leave(void)
{
    if (!s_net_paused) {
        return;
    }
    s_net_paused = false;
    if (s_paused) {
        if (espaudiocore_resume() == ESP_OK) {
            s_paused = false;
    s_rate_skip_done = false;
            ESP_LOGI(TAG, "联网请求结束，继续播放");
        }
    }
}

int music_player_scan_enter(void)
{
    /* 只有"正在出声"才停：暂停态本来就不占 CPU/DMA 带宽，也不该替用户把
       暂停会话拆掉（拆了就丢了播放位置，扫完按播放会从头开始）。 */
    const bool was_playing = espaudiocore_is_running() && !s_paused;
    const int idx = s_cur;

    if (s_paused) {
        ESP_LOGI(TAG, "扫描期间保持暂停（不动解码会话）");
        return -1;
    }

    if (was_playing) {
        /* 与 music_player_play() 里换曲的做法一致：主动停止时的 ABORTED
         * 不能被记成"文件坏了"，否则扫描完第一首就会被"全部打不开"拦下 */
        s_player_stopping = true;
        esp_err_t err = espaudiocore_stop();
        s_ignore_err_until_us = esp_timer_get_time() + 800 * 1000;
        s_player_stopping = false;
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "扫描前停止播放失败：%s（继续扫描）", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "扫描前停止播放，已释放解码任务与解码器");
        }
    }

    /* 会话结束后这些状态都作废，避免界面还显示旧曲目的时长/码率 */
    s_paused = false;
    s_rate = 0;
    s_bits = 0;
    s_ch = 0;
    s_rate_skip_done = false;
    s_eos = false;
    s_error = false;

    player_ui_set_playing(false);
    player_ui_set_progress(0);
    player_ui_set_time("0:00", "0:00");

    if (!was_playing || idx < 0) {
        return -1;
    }
    return idx;
}

void music_player_scan_leave(int resume_idx)
{
    if (resume_idx >= 0) resume_idx = s_cur;
    if (resume_idx < 0 || resume_idx >= s_count) {
        if (resume_idx >= s_count) {
            ESP_LOGI(TAG, "扫描后曲目变少，第 %d 首已不存在，不恢复播放", resume_idx);
        }
        return;
    }
    ESP_LOGI(TAG, "扫描结束，继续播放第 %d 首", resume_idx);
    music_player_post_play(resume_idx);
}

bool music_player_is_playing(void)
{
    return espaudiocore_is_running() && !s_paused && !music_player_external_finished();
}

bool music_player_external_finished(void)
{
    return s_external && atomic_load(&s_external_finished);
}

int64_t music_player_position_ms(void)
{
    return espaudiocore_get_position_ms();
}

uint8_t music_player_progress_percent(void)
{
    int64_t pos = espaudiocore_get_position_ms();
    int64_t dur = music_player_duration_ms();
    if (dur <= 0) {
        return 0;
    }
    int pct = (int)((pos * 100) / dur);
    if (pct < 0) {
        pct = 0;
    }
    if (pct > 100) {
        pct = 100;
    }
    return (uint8_t)pct;
}

int64_t music_player_duration_ms(void)
{
    int64_t duration = espaudiocore_get_duration_ms();
    return duration <= 0 && s_external && s_external_duration > 0 ? s_external_duration : duration;
}

bool music_player_is_external(void)
{
    return s_external;
}

void music_player_release(void)
{
    if (espaudiocore_is_running()) {
        /* 与换曲同一个套路：主动停止时解码器可能补一个 ABORTED，
         * 用 s_player_stopping + 静默窗把它挡掉，别记成"文件坏了" */
        s_player_stopping = true;
        esp_err_t err = espaudiocore_stop();
        s_ignore_err_until_us = esp_timer_get_time() + 800 * 1000;
        s_player_stopping = false;
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "已停止本地播放（解码任务/解码器/DMA 已释放）");
        } else {
            ESP_LOGW(TAG, "停止本地播放失败：%s", esp_err_to_name(err));
        }
    }

    /* 会话没了，这些状态都作废，免得界面还显示上一首的时长/码率 */
    s_paused = false;
    s_rate = 0;
    s_bits = 0;
    s_ch = 0;
    s_dac_rate = 0;
    s_rate_skip_done = false;
    s_eos = false;
    s_error = false;
    s_fail_streak = 0;
    s_skip_pending = false;
    s_fallback_requested = false;
    s_external = false;

    cover_art_clear();
    lyrics_clear();

    player_ui_set_playing(false);
    player_ui_set_progress(0);
    player_ui_set_time("0:00", "0:00");

    ESP_LOGI(TAG, "播放会话已释放（进入在线音乐）");
}
