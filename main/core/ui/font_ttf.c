/**
 * @file font_ttf.c
 * @brief 从 SD 卡用 FreeType 加载 .ttf 字体
 */

#include "font_ttf.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"

static const char *TAG = "font_ttf";

/* 目录名 / 文件名来自 Kconfig，留空也能编译 */
#ifndef CONFIG_FONT_TTF_DIR
#define CONFIG_FONT_TTF_DIR "/sdcard/fonts"
#endif
#ifndef CONFIG_FONT_TTF_NAME
#define CONFIG_FONT_TTF_NAME ""
#endif
#ifndef CONFIG_FONT_TTF_SIZE
#define CONFIG_FONT_TTF_SIZE 24
#endif

/* 标题字号：比正文大 4px，播放页顶部的歌名用它 */
#define FONT_TTF_HEADING_SIZE 28
#define FONT_TTF_LYRICS_SIZE 26
static lv_font_t *s_lyrics;

#define FONT_TTF_PATH_MAX  160
#define FONT_TTF_NAME_MAX  64
#define FONT_TTF_MAX_SCAN  64

static void *s_font_data;
static size_t s_font_size;
static lv_font_t *s_font;                       /* FreeType 生成的位图字体（正文 24px） */
static lv_font_t *s_heading;                    /* 标题用大一号字体（28px），懒创建 */
static char s_path[FONT_TTF_PATH_MAX];          /* 完整路径 */
static char s_name[FONT_TTF_NAME_MAX];          /* 文件名 */

/* 候选字体：文件名 + 是否中文字体的打分 */
typedef struct {
    char name[FONT_TTF_NAME_MAX];
    int score;
} font_candidate_t;

/**
 * 把文件名安全地拷进定长缓冲（d_name 最长 256 字节，直接 snprintf 会触发
 * -Werror=format-truncation）
 */
static void copy_name(char *dst, size_t dst_len, const char *src)
{
    size_t n = strnlen(src, dst_len - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/**
 * 判断扩展名是否是 FreeType 认的字体（ttf/otf/ttc/font）
 */
static bool is_font_file(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (dot == NULL) {
        return false;
    }
    dot++;
    char ext[6] = { 0 };
    for (int i = 0; i < 5 && dot[i] != '\0'; i++) {
        ext[i] = (char)tolower((unsigned char)dot[i]);
    }
    return strcmp(ext, "ttf") == 0 || strcmp(ext, "otf") == 0 ||
           strcmp(ext, "ttc") == 0 || strcmp(ext, "font") == 0;
}

/**
 * 给候选字体打分：本工程最想要的是带中文字形的字体，
 * 名字里出现这些关键字的（不分大小写）加分。
 */
static int score_font_name(const char *name)
{
    char lower[FONT_TTF_NAME_MAX];
    size_t n = strlen(name);
    if (n >= sizeof(lower)) {
        n = sizeof(lower) - 1;
    }
    for (size_t i = 0; i < n; i++) {
        lower[i] = (char)tolower((unsigned char)name[i]);
    }
    lower[n] = '\0';

    int score = 0;
    /* 明确的中文字体：命中最多的优先 */
    if (strstr(lower, "sourcehan")) score += 60;       /* 思源黑体 */
    if (strstr(lower, "droidsansfallback")) score += 60;
    if (strstr(lower, "cjk")) score += 50;
    if (strstr(lower, "notosans")) score += 20;
    if (strstr(lower, "msyh") || strstr(lower, "yahei")) score += 40;
    if (strstr(lower, "simhei") || strstr(lower, "hei")) score += 30;
    if (strstr(lower, "song") || strstr(lower, "serif")) score += 10;
    if (strstr(lower, "han")) score += 30;             /* Han Sans / HanSerif */
    return score;
}

/**
 * 在字体目录里挑一个字体文件。
 * @param[out] out_name 选中的文件名
 * @return true 找到
 */
static bool pick_font_file(char *out_name, size_t out_len)
{
    /* Kconfig 指定了文件名就用它 */
    if (CONFIG_FONT_TTF_NAME[0] != '\0') {
        snprintf(out_name, out_len, "%s", CONFIG_FONT_TTF_NAME);
        ESP_LOGI(TAG, "使用配置指定的字体文件：%s", out_name);
        return true;
    }

    DIR *dir = opendir(CONFIG_FONT_TTF_DIR);
    if (dir == NULL) {
        ESP_LOGE(TAG, "打不开字体目录 %s（SD 卡没挂载或目录不存在）", CONFIG_FONT_TTF_DIR);
        return false;
    }

    font_candidate_t best = { 0 };
    int found = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        if (!is_font_file(ent->d_name)) {
            continue;
        }
        found++;
        ESP_LOGI(TAG, "  发现字体：%s", ent->d_name);
        int score = score_font_name(ent->d_name);
        if (score > best.score || best.name[0] == '\0') {
            best.score = score;
            copy_name(best.name, sizeof(best.name), ent->d_name);
        }
        if (found >= FONT_TTF_MAX_SCAN) {
            break;
        }
    }
    closedir(dir);

    if (found == 0 || best.name[0] == '\0') {
        ESP_LOGW(TAG, "%s 里没有 .ttf/.otf 字体文件", CONFIG_FONT_TTF_DIR);
        return false;
    }

    snprintf(out_name, out_len, "%s", best.name);
    ESP_LOGI(TAG, "选中字体：%s（打分 %d，共 %d 个候选）", out_name, best.score, found);
    return true;
}

static bool glyph_available(const lv_font_t *font, uint32_t cp, const char *what)
{
    lv_font_glyph_dsc_t dsc;
    memset(&dsc, 0, sizeof(dsc));
    bool ok = lv_font_get_glyph_dsc(font, &dsc, cp, 0);
    ESP_LOGI(TAG, "  字形 %s (U+%04X)：%s", what, (unsigned)cp, ok ? "有" : "缺");
    return ok;
}

/* LVGL 8.4 的 FreeType 缓存管理器要先建好（9.x 是 lv_init 里自动做的） */
static bool s_ft_ready;

static bool ensure_freetype(void)
{
    if (s_ft_ready) {
        return true;
    }
    /* 4 个 face（正文 24 / 标题 28 / 预留）、8 个 size。
     * 字形缓存预算必须跟 Kconfig 一致：8.4 的 FTC 缓存从内部 RAM 分配，
     * 之前写死 256KB 远大于内部堆余量（~135KB），预热列表曲名时会把内部 RAM
     * 吃光 → 解码任务栈（12KB）/ I2S DMA 描述符 / SD DMA 缓冲分配失败，
     * 表现为"连续切歌后解码失败"。这里改读 CONFIG_LV_FREETYPE_CACHE_SIZE（48KB）。 */
    if (!lv_freetype_init(4, 8, (uint32_t)CONFIG_LV_FREETYPE_CACHE_SIZE)) {
        return false;
    }
    s_ft_ready = true;
    return true;
}

static void cache_font_file(size_t size)
{
    if (!size || size > 6 * 1024 * 1024 ||
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < size + 6 * 1024 * 1024) return;
    void *data = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) return;
    FILE *file = fopen(s_path, "rb");
    size_t bytes = file ? fread(data, 1, size, file) : 0;
    if (file) fclose(file);
    if (bytes != size) {
        heap_caps_free(data);
        return;
    }
    s_font_data = data;
    s_font_size = size;
    ESP_LOGI(TAG, "TTF PSRAM: %u B", (unsigned)size);
}

static lv_font_t *create_ft_font(const char *path, int size)
{
    lv_ft_info_t info;
    memset(&info, 0, sizeof(info));
    info.name = path;
    info.mem = s_font_data;
    info.mem_size = s_font_size;
    info.weight = (uint16_t)size;
    info.style = FT_FONT_STYLE_NORMAL;
    if (!lv_ft_font_init(&info) || info.font == NULL) {
        return NULL;
    }
    return info.font;
}

esp_err_t font_ttf_prepare(void)
{
    if (s_font || s_font_data) return ESP_ERR_INVALID_STATE;

    char name[FONT_TTF_NAME_MAX] = { 0 };
    if (!pick_font_file(name, sizeof(name))) {
        return ESP_ERR_NOT_FOUND;
    }

    snprintf(s_path, sizeof(s_path), "%s/%s", CONFIG_FONT_TTF_DIR, name);

    struct stat st;
    if (stat(s_path, &st) != 0) {
        ESP_LOGE(TAG, "字体文件不存在：%s", s_path);
        s_path[0] = '\0';
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "加载 %s（%ld 字节，字号 %dpx）", s_path, (long)st.st_size,
             (int)CONFIG_FONT_TTF_SIZE);

    snprintf(s_name, sizeof(s_name), "%s", name);
    if (st.st_size > 0) cache_font_file((size_t)st.st_size);
    return ESP_OK;
}

esp_err_t font_ttf_init(void)
{
    if (!s_path[0]) return ESP_ERR_INVALID_STATE;
    /* 位图模式：FreeType 按 24px 光栅化并缓存字形位图（不是矢量轮廓）
     * LVGL 8.4 必须先 lv_freetype_init()（缓存管理器建好后 lv_ft_font_init 才能用） */
    if (!ensure_freetype()) {
        ESP_LOGE(TAG, "FreeType 初始化失败");
        font_ttf_deinit();
        return ESP_FAIL;
    }
    s_font = create_ft_font(s_path, CONFIG_FONT_TTF_SIZE);
    if (!s_font && s_font_data) {
        heap_caps_free(s_font_data);
        s_font_data = NULL;
        s_font_size = 0;
        s_font = create_ft_font(s_path, CONFIG_FONT_TTF_SIZE);
    }
    if (s_font == NULL) {
        ESP_LOGE(TAG, "FreeType 创建字体失败：%s（文件损坏或不是受支持的字体格式）", s_path);
        s_path[0] = '\0';
        return ESP_FAIL;
    }



    /* 诊断：确认字库是否带中文字形（缺字时界面会画成占位方块） */
    ESP_LOGI(TAG, "字体就绪：行高 %dpx，基线 %dpx", (int)s_font->line_height,
             (int)s_font->base_line);
    glyph_available(s_font, 'A', "A");
    glyph_available(s_font, 0x6C38, "永");
    return ESP_OK;
}

void font_ttf_deinit(void)
{
    if (s_lyrics) {
        lv_ft_font_destroy(s_lyrics);
        s_lyrics = NULL;
    }
    if (s_heading != NULL) {
        lv_ft_font_destroy(s_heading);
        s_heading = NULL;
    }
    if (s_font != NULL) {
        lv_ft_font_destroy(s_font);
        s_font = NULL;
    }
    heap_caps_free(s_font_data);
    s_font_data = NULL;
    s_font_size = 0;
    s_path[0] = '\0';
    s_name[0] = '\0';
}

bool font_ttf_is_ready(void)
{
    return s_font != NULL;
}

/** UTF-8 解码一个字符，返回它占的字节数；非法字节按单字节跳过 */
static int utf8_decode(const char *s, uint32_t *cp)
{
    const unsigned char *p = (const unsigned char *)s;
    if (p[0] < 0x80) {
        *cp = p[0];
        return 1;
    }
    if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
        return 2;
    }
    if ((p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        return 3;
    }
    if ((p[0] & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
              ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        return 4;
    }
    *cp = p[0];
    return 1;
}

int font_ttf_prewarm(const char *text, int max_glyphs)
{
    if (s_font == NULL || text == NULL || max_glyphs <= 0) {
        return 0;
    }

    int used = 0;
    int glyphs = 0;
    while (text[used] != '\0' && glyphs < max_glyphs) {
        uint32_t cp = 0;
        const int len = utf8_decode(text + used, &cp);
        lv_font_glyph_dsc_t dsc;
        /* 8.4：get_glyph_dsc 取度量，get_glyph_bitmap 触发 FreeType 光栅化并进缓存。
         * 8.4 没有 lv_font_glyph_release_draw_data，位图归字体自己管，不用释放。 */
        if (lv_font_get_glyph_dsc(s_font, &dsc, cp, 0)) {
            lv_font_get_glyph_bitmap(s_font, cp);
        }
        used += len;
        glyphs++;
    }
    return used;
}

const lv_font_t *font_ttf_get_lyrics(void)
{
    if (!s_font || CONFIG_FONT_TTF_SIZE == FONT_TTF_LYRICS_SIZE) return s_font;
    if (!s_lyrics) {
        s_lyrics = create_ft_font(s_path, FONT_TTF_LYRICS_SIZE);
        if (!s_lyrics) ESP_LOGW(TAG, "26px lyrics unavailable, using body font");
    }
    return s_lyrics ? s_lyrics : s_font;
}

const lv_font_t *font_ttf_get_heading(void)
{
    if (s_font == NULL) {
        return NULL; /* 正文字体都没加载成功，别硬造 */
    }
    if (s_heading == NULL) {
        /* 同一个 ttf 文件再开一个 face：FreeType 会各自缓存字形，代价只是多一份 cache 条目 */
        s_heading = create_ft_font(s_path, FONT_TTF_HEADING_SIZE);
        if (s_heading != NULL) {
            ESP_LOGI(TAG, "标题字体就绪：%dpx，行高 %dpx", (int)FONT_TTF_HEADING_SIZE,
                     (int)s_heading->line_height);
        } else {
            ESP_LOGW(TAG, "标题字体创建失败，退回 %dpx", (int)FONT_TTF_HEADING_SIZE);
        }
    }
    return s_heading;
}

const lv_font_t *font_ttf_get(void)
{
    return s_font;
}

const char *font_ttf_get_path(void)
{
    return s_path;
}

const char *font_ttf_get_file_name(void)
{
    return s_name;
}
