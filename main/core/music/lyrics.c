/**
 * @file lyrics.c
 * @brief LRC 歌词解析实现（见 lyrics.h 的说明）
 */
#include "core/music/lyrics.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "lyrics";

#define LYRICS_MAX_LINES   256  /* 一首歌的歌词行数上限，超出的丢掉（正常 LRC 远小于此） */
#define LYRICS_TEXT_MAX    160  /* 单行文本上限；中文字 3 字节，够放 50 来个汉字 */
#define LYRICS_FILE_MAX    (192 * 1024) /* .lrc 文件大小上限，防呆：读进 PSRAM 再解析 */
#define LYRICS_TITLE_MAX   64
#define LYRICS_PATH_MAX    192

typedef struct {
    int64_t ms;                       /* 该行开始显示的时间 */
    char text[LYRICS_TEXT_MAX];       /* UTF-8 文本 */
} lyric_line_t;

static lyric_line_t *s_lines;                  /* PSRAM，按行数动态分配 */
static int s_count;
static int s_capacity;
static char s_title[LYRICS_TITLE_MAX];
static int64_t s_offset_ms;                    /* [offset:] 标签，单位毫秒 */
static bool s_timed;                           /* 是否真的带时间轴（内嵌 USLT 不带） */

/* ------------------------------------------------------------------ */
/* 工具                                                               */
/* ------------------------------------------------------------------ */

/** 按 UTF-8 合法性粗判：遇到不合法的多字节序列说明多半是 GBK 文件 */
static bool looks_like_utf8(const char *s, int len)
{
    int i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        int extra;
        if (c < 0x80) {
            extra = 0;
        } else if ((c & 0xE0) == 0xC0) {
            extra = 1;
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
        } else {
            return false;
        }
        if (i + extra >= len) {
            return false;
        }
        for (int k = 1; k <= extra; k++) {
            if (((unsigned char)s[i + k] & 0xC0) != 0x80) {
                return false;
            }
        }
        i += extra + 1;
    }
    return true;
}

/** 把 src 按 dst_len 拷进 dst，尽量不把一个 UTF-8 字符切成两半 */
static void copy_text(char *dst, size_t dst_len, const char *src, size_t src_len)
{
    size_t n = src_len;
    if (n > dst_len - 1) {
        n = dst_len - 1;
        /* 回退掉尾部残缺的多字节序列：最后字节若是 10xxxxxx 就一路退回字符首 */
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/** 解析 "[mm:ss]" / "[mm:ss.xx]" / "[mm:ss:xx]" 里的时间，p 指向 '[' 之后 */
static bool parse_time_tag(const char *p, int len, int64_t *out_ms)
{
    int i = 0;
    int mm = 0;
    int ss = 0;
    int frac = 0;
    int digits = 0;

    while (i < len && isdigit((unsigned char)p[i]) && digits < 3) {
        mm = mm * 10 + (p[i] - '0');
        i++;
        digits++;
    }
    if (digits == 0 || i >= len || p[i] != ':') {
        return false;
    }
    i++;

    digits = 0;
    while (i < len && isdigit((unsigned char)p[i]) && digits < 2) {
        ss = ss * 10 + (p[i] - '0');
        i++;
        digits++;
    }
    if (digits == 0) {
        return false;
    }

    if (i < len && (p[i] == '.' || p[i] == ':')) {
        i++;
        digits = 0;
        while (i < len && isdigit((unsigned char)p[i]) && digits < 3) {
            frac = frac * 10 + (p[i] - '0');
            i++;
            digits++;
        }
        /* ".5" 当 500ms，".50" 当 500ms，".500" 当 500ms */
        for (int k = digits; k < 3; k++) {
            frac *= 10;
        }
    }

    if (i != len) {
        return false; /* 还有别的字符，说明不是纯时间标签 */
    }
    *out_ms = (int64_t)mm * 60000 + (int64_t)ss * 1000 + frac;
    return true;
}

/** 追加一行（超出行数上限后静默丢弃） */
static void add_line(int64_t ms, const char *text, size_t text_len)
{
    if (s_count >= s_capacity) {
        return;
    }
    /* 纯音乐段落常见"只有时间没有文字"，当成空行保留会让列表里出现空档，
       这里直接跳过。 */
    bool only_space = true;
    for (size_t i = 0; i < text_len; i++) {
        if (!isspace((unsigned char)text[i])) {
            only_space = false;
            break;
        }
    }
    if (only_space) {
        return;
    }

    lyric_line_t *l = &s_lines[s_count];
    l->ms = ms + s_offset_ms;
    /* 拷文本时顺手清掉控制字符：ID3 的 SYLT 会在文字后面跟两个字节的时间戳，
       当成字符串读到时会混出 0x01 之类不可见字符，直接在屏幕上显示成豆腐块。 */
    size_t n = 0;
    const size_t cap = sizeof(l->text) - 1;
    for (size_t i = 0; i < text_len && n < cap; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c < 0x20 || c == 0x7F) {
            continue;
        }
        l->text[n++] = (char)c;
    }
    /* 截断可能落在多字节序列中间，退回字符首 */
    while (n > 0 && ((unsigned char)l->text[n] & 0xC0) == 0x80) {
        n--;
    }
    l->text[n] = '\0';
    if (n == 0) {
        return;
    }
    s_count++;
}

static int line_cmp(const void *a, const void *b)
{
    const lyric_line_t *x = (const lyric_line_t *)a;
    const lyric_line_t *y = (const lyric_line_t *)b;
    if (x->ms < y->ms) {
        return -1;
    }
    if (x->ms > y->ms) {
        return 1;
    }
    return 0;
}

/** 把 "xxx.lrc" 拼出来：把音频扩展名换成 lrc，再试全大写/全小写 */
static bool build_lrc_path(const char *audio_path, char *out, size_t out_len)
{
    const char *dot = strrchr(audio_path, '.');
    size_t base_len = dot ? (size_t)(dot - audio_path) : strlen(audio_path);
    if (base_len + 5 >= out_len) {
        return false;
    }
    memcpy(out, audio_path, base_len);
    out[base_len] = '\0';

    static const char *exts[] = {"lrc", "LRC", "Lrc"};
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        snprintf(out + base_len, out_len - base_len, ".%s", exts[i]);
        FILE *f = fopen(out, "rb");
        if (f != NULL) {
            fclose(f);
            return true;
        }
    }
    out[base_len] = '\0';
    return false;
}

/* ------------------------------------------------------------------ */
/* 对外接口                                                           */
/* ------------------------------------------------------------------ */

void lyrics_clear(void)
{
    if (s_lines != NULL) {
        heap_caps_free(s_lines);
        s_lines = NULL;
    }
    s_count = 0;
    s_capacity = 0;
    s_offset_ms = 0;
    s_title[0] = '\0';
    s_timed = false;
}

/**
 * 解析一段歌词文本（就地改写 buffer：换行与行尾 '\0'）
 *
 * @param p             待解析文本（UTF-8，已跳过 BOM）
 * @param allow_untimed true 表示"没有时间标签的行也保留"（内嵌 USLT 就是整段散文）；
 *                      .lrc 文件传 false，否则 [ar:][al:] 这类行会被当成歌词塞进来。
 */
static void parse_body(char *p, bool allow_untimed)
{
    /* 先扫一遍 [offset:]，因为后面加行时要用到它 */
    char *scan = p;
    while ((scan = strstr(scan, "[offset:")) != NULL) {
        s_offset_ms = strtoll(scan + 8, NULL, 10);
        ESP_LOGI(TAG, "歌词时间偏移 %lld ms", (long long)s_offset_ms);
        break;
    }

    char *line = p;
    while (line != NULL && *line != '\0' && s_count < s_capacity) {
        char *nl = strchr(line, '\n');
        size_t line_len = nl ? (size_t)(nl - line) : strlen(line);
        if (nl != NULL) {
            *nl = '\0';
            nl++;
        }
        if (line_len > 0 && line[line_len - 1] == '\r') {
            line_len--;
            line[line_len] = '\0';
        }

        /* 反复吃掉行首标签；时间标签累积下来，遇到文字时一次性展开 */
        int64_t times[8];
        int nt = 0;
        char *cur = line;
        size_t remain = line_len;
        while (remain > 0 && cur[0] == '[') {
            char *close = memchr(cur, ']', remain);
            if (close == NULL) {
                break;
            }
            size_t tag_len = (size_t)(close - cur) - 1;
            int64_t t = 0;
            if (parse_time_tag(cur + 1, (int)tag_len, &t)) {
                if (nt < (int)(sizeof(times) / sizeof(times[0]))) {
                    times[nt++] = t;
                }
            } else if (tag_len >= 2 && (cur[1] == 't' || cur[1] == 'T') && (cur[2] == 'i' || cur[2] == 'I')) {
                /* [ti:标题] */
                size_t n = tag_len > 3 ? tag_len - 3 : 0;
                if (n > 0 && s_title[0] == '\0') {
                    copy_text(s_title, sizeof(s_title), cur + 4, n);
                }
            }
            size_t consumed = (size_t)(close - cur) + 1;
            cur += consumed;
            remain -= consumed;
        }

        if (remain > 0) {
            if (nt > 0) {
                for (int i = 0; i < nt; i++) {
                    add_line(times[i], cur, remain);
                }
                s_timed = true;
            } else if (allow_untimed) {
                add_line(0, cur, remain);
            }
        }

        line = nl;
    }
}

/** 分配行缓冲（PSRAM 优先） */
static esp_err_t alloc_lines(void)
{
    s_lines = heap_caps_calloc(LYRICS_MAX_LINES, sizeof(lyric_line_t),
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_lines == NULL) {
        s_lines = heap_caps_calloc(LYRICS_MAX_LINES, sizeof(lyric_line_t), MALLOC_CAP_8BIT);
    }
    if (s_lines == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_capacity = LYRICS_MAX_LINES;
    return ESP_OK;
}

esp_err_t lyrics_load(const char *audio_path)
{
    lyrics_clear();
    if (audio_path == NULL || audio_path[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    char path[LYRICS_PATH_MAX];
    if (!build_lrc_path(audio_path, path, sizeof(path))) {
        return ESP_ERR_NOT_FOUND;
    }

    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return ESP_FAIL;
    }
    long size = ftell(f);
    rewind(f);
    if (size <= 0 || size > LYRICS_FILE_MAX) {
        fclose(f);
        ESP_LOGW(TAG, "歌词文件大小异常（%ld 字节），跳过：%s", size, path);
        return ESP_ERR_INVALID_SIZE;
    }

    char *buf = heap_caps_malloc((size_t)size + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = heap_caps_malloc((size_t)size + 1, MALLOC_CAP_8BIT);
    }
    if (buf == NULL) {
        fclose(f);
        return ESP_ERR_NO_MEM;
    }
    size_t got = fread(buf, 1, (size_t)size, f);
    fclose(f);
    buf[got] = '\0';

    /* 跳过 UTF-8 BOM */
    char *p = buf;
    if (got >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) {
        p += 3;
    }
    size_t body_len = got - (size_t)(p - buf);
    if (!looks_like_utf8(p, (int)body_len)) {
        ESP_LOGW(TAG, "歌词文件不是 UTF-8（多半是 GBK），可能显示成乱码：%s", path);
    }

    if (alloc_lines() != ESP_OK) {
        heap_caps_free(buf);
        return ESP_ERR_NO_MEM;
    }

    parse_body(p, false);
    heap_caps_free(buf);

    if (s_count == 0) {
        lyrics_clear();
        return ESP_ERR_INVALID_STATE;
    }

    qsort(s_lines, (size_t)s_count, sizeof(lyric_line_t), line_cmp);
    ESP_LOGI(TAG, "已加载歌词 %d 行（%s）：%s", s_count, s_timed ? "带时间轴" : "无时间轴", path);
    return ESP_OK;
}

esp_err_t lyrics_set_embedded(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    /* 侧车 .lrc 带时间轴时优先：它比标签里的整段文本更适合滚动高亮 */
    if (s_timed && s_count > 0) {
        ESP_LOGI(TAG, "已有定时歌词，忽略内嵌歌词（%d 字节）", (int)strlen(text));
        return ESP_ERR_NOT_FOUND;
    }

    lyrics_clear();

    size_t len = strlen(text);
    char *buf = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = heap_caps_malloc(len + 1, MALLOC_CAP_8BIT);
    }
    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(buf, text, len + 1);

    char *p = buf;
    if (len >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) {
        p += 3;
    }

    if (alloc_lines() != ESP_OK) {
        heap_caps_free(buf);
        return ESP_ERR_NO_MEM;
    }
    parse_body(p, true);
    heap_caps_free(buf);

    if (s_count == 0) {
        lyrics_clear();
        return ESP_ERR_INVALID_STATE;
    }
    if (s_timed) {
        qsort(s_lines, (size_t)s_count, sizeof(lyric_line_t), line_cmp);
    }
    ESP_LOGI(TAG, "已加载内嵌歌词 %d 行（%s）", s_count, s_timed ? "带时间轴" : "无时间轴");
    return ESP_OK;
}

bool lyrics_is_timed(void)
{
    return s_timed;
}

bool lyrics_available(void)
{
    return s_count > 0;
}

int lyrics_count(void)
{
    return s_count;
}

const char *lyrics_line_text(int idx)
{
    if (idx < 0 || idx >= s_count) {
        return NULL;
    }
    return s_lines[idx].text;
}

int64_t lyrics_line_time(int idx)
{
    if (idx < 0 || idx >= s_count) {
        return 0;
    }
    return s_lines[idx].ms;
}

int lyrics_index_at(int64_t ms)
{
    if (s_count <= 0 || !s_timed) {
        return -1; /* 没有时间轴：不猜当前行，界面就只把歌词列出来 */
    }
    int idx = 0;
    for (int i = 0; i < s_count; i++) {
        if (s_lines[i].ms <= ms) {
            idx = i;
        } else {
            break;
        }
    }
    return idx;
}

const char *lyrics_title(void)
{
    return s_title;
}
