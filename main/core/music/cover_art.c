/**
 * @file cover_art.c
 * @brief 封面解码：esp_new_jpeg 软解出 RGB565 → 中心裁方缩放 → 分带揭幕到背景
 *
 * 几个关键设计：
 *  1. 用**软件**解码（托管组件 esp_new_jpeg）：静态封面图一次一张，不值得占着
 *     S31 的硬件 JPEG codec——那台引擎留给 MJPEG 视频解码（每帧都要过它）。
 *  2. 画布只分配一次（423,200 字节 RGB565，放 PSRAM），LVGL 的 lv_image_dsc_t 永远
 *     指向它；换曲时只是清零重画，不重新分配——避免反复申请 400KB 级别的块。
 *  3. 中心裁方：封面大多不是正方形，按长边居中裁成正方形再缩放到 460，
 *     比直接拉成 460x460 好看（后者会把人脸压扁）。
 *  4. 缩放用最近邻：一遍遍历把 460x460 目标行写满，不做双线性（背景图会被 50%
 *     黑色蒙版压暗，插值差异看不出来）。
 *  5. 分带刷新：每 46 行写完就 invalidate 一条横带，整张图"从上往下刷出来"。
 */
#include "core/music/cover_art.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "core/ui/lvgl_port.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_ipc.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "lvgl.h"
#include "ui/player_ui.h"

static const char *TAG = "cover";

#define COVER_SIZE       460                       /* 画布边长：与屏幕一致 */
/* 画布用 RGB565，且是"LVGL 原生字节序"（数值 = R<<11|G<<5|B）。
   硬件解码按 rgb_order=BGR 输出的正是这个序（见下面 decode_current 的注释）；
   面板要的大端字节序由 lvgl_port 的 flush_cb 统一交换，不需要在这里手工换字节。 */
#define COVER_STRIDE     (COVER_SIZE * 2)          /* RGB565：一行 920 字节 */
#define COVER_BYTES      (COVER_STRIDE * COVER_SIZE)
/* 画布在 PSRAM 里，解码在 CPU1、LVGL 绘制在 CPU0，跨核要按 cache 行（64 字节）
   做同步：所以分配长度和对齐都按 64 向上取整，msync 的长度也用它 */
#define COVER_ALLOC      (((COVER_BYTES) + 63u) & ~63u)
/* 封面 JPEG 上限：ID3 APIC 里常见 100~600KB，2MB 与参考项目一致，
   真正超限的多半不是封面（某些文件塞了整张高分辨率插图）。 */
#define COVER_JPEG_MAX   (2 * 1024 * 1024)
/* 软解的尺寸上限：再大输出缓冲要几 MB、解码也慢，不值得做背景；
   超限的封面落到"同目录封面 → 占位图"两层兜底。 */
#define COVER_MAX_DIM 2048       /* 再大就放弃：2048² 的 RGB565 = 8 MB，PSRAM 还放得下 */
/* 弱封面（picture type ≠ 3，例如 artist 头像）等多久才肯自己上屏：
   期间如果来了正面图，就用正面图。 */
#define COVER_WEAK_GRACE_MS 300

/* 扫描时预渲染的 460x460 RGB565 原始像素放在 <music>/.cover/<文件名>.raw，
   播放时直接读进来就能上屏，不必再解 JPEG、不必再缩放。 */
#define COVER_RAW_SUBDIR "/.cover"
#define COVER_RAW_EXT    ".raw"

/* 通用封面：没有内嵌封面、同目录也没有封面的曲目（比如听力音频）统一用这张图。
   放在卡上而不是编进固件，换图不用重新烧录；第一次用到时解一遍缓存起来。 */
#define COVER_GENERIC_PATH "/sdcard/night7/nocover.jpg"
#define COVER_TASK_STACK (8 * 1024)
#define COVER_TASK_PRIO  2       /* 与 LVGL 任务同级：2048² 解码要 1 s，独占 CPU 会让
                                    界面卡住整整一秒；同级轮转至少还能刷画面 */
#define COVER_TASK_CORE  1       /* 封面也是解码活：跟音频解码一起放 CPU1，别抢 UI 的核 */
/* 曲目路径长度：与 music_player 的 MUSIC_PATH_LEN 一致 */
#define COVER_PATH_LEN   192

static uint8_t *s_canvas;        /* 460x460 RGB565，**正在显示**的那块，PSRAM */
static uint8_t *s_work;          /* 另一块画布：新封面先在这里拼好，再一次性换上 */
static uint8_t *s_buf_a;         /* 两块画布的原始指针，交换 s_canvas/s_work 时用 */
static uint8_t *s_buf_b;
static uint8_t *s_jpeg;          /* 当前封面的原始 JPEG 字节，PSRAM */
static size_t s_jpeg_len;        /* 已拷贝的字节数，0 表示"没有待解码的封面" */
static size_t s_jpeg_off;        /* JPEG 起始偏移：APIC 帧体前面可能还有 mime/描述文本 */
// Only the worker touches the decoder scratch buffer and s_track_path.
// Producers transfer ownership of a pending image under this short lock.
static SemaphoreHandle_t s_guard;
static unsigned s_epoch, s_job;
static char s_next_path[COVER_PATH_LEN];
static uint8_t *s_pending;
static size_t s_pending_len;
static bool s_jpeg_weak;         /* 这份 JPEG 只是"弱封面"（picture type ≠ 3） */
static bool s_visible;           /* 画布当前是否已经挂到界面上 */
static bool s_track_has_cover;   /* 当前曲目的背景已定（内嵌封面/目录封面/占位图） */
static bool s_want_fallback;     /* 上层报告"没有内嵌封面"，要去找目录封面/占位图 */
static char s_track_path[COVER_PATH_LEN]; /* 当前曲目路径，用于找同目录封面 */
static bool s_raw_pending;                /* 本曲目待尝试预渲染文件 */
static bool s_raw_hit;                    /* 本曲目已用上预渲染文件（内嵌图就忽略） */
static lv_image_dsc_t s_dsc[2];  /* 每个画布一个常驻描述符（LVGL 只存指针，不能是栈变量） */
static int s_visible_slot;       /* 屏上显示的是哪一块（0=buf_a, 1=buf_b） */
static uint8_t *s_generic;       /* 通用封面解好的 460x460（PSRAM），只解一次 */
static bool s_generic_ready;     /* 通用封面已缓存 */
static bool s_generic_missing;   /* 卡上没有这张图：本次开机不再反复 fopen */
static SemaphoreHandle_t s_wake;
static TaskHandle_t s_task;

/* ---- 歌词页的模糊底图 ----
 *
 * 为什么自己算而不用 LVGL 的 blur 样式：
 *   LVGL 的软件模糊是"四方向 IIR 低通"，SPEED/AUTO 质量下会隔像素采样（skip_cnt=2），
 *   出来像拖影；PRECISION 全像素又要每次重绘 460x460 重算一遍，滚歌词时扛不住。
 *   这里用教科书做法，只在换封面时算一次：
 *     不再做模糊（用户要求）：歌词页背景直接用原封面 + 一层浅黑遮罩
 *   之后歌词页只是画一张普通图片，滚动/切行都不花额外 CPU。
 *
 */
static uint32_t s_cover_gen = 1; /* 封面代数：每换上一张新封面就 +1，界面靠它判断要不要换图 */

/* 前向声明：占位图要在绘制前先挂上画布，而画布挂载函数定义在后面 */
static void commit_canvas(void);
static void fill_descriptor(lv_image_dsc_t *d, uint8_t *data);
static void blit_scaled(const uint8_t *pix, int width, int height, uint8_t *dst);
static bool decode_jpeg_into(uint8_t *dst);

/* 软件解码器句柄：懒创建后常驻（解码器内部自己管工作缓冲，反复 open/close 反而慢）。
   ⚠ 只在 cover 任务里用，天然串行。
   ⚠ 创建失败只试一次，之后整机不显示封面，避免每首歌都重试并刷日志。
   ⚠ 不用解码器的内部缩放（scale）：实测 2048² 缩到 1024² 要 5926 ms 并触发看门狗，
     而整张解出来只要 1033 ms —— 这个库的 scale 路径比整解还慢，别开。 */
static jpeg_dec_handle_t s_dec;
static bool s_dec_broken;

/** 子串查找（忽略大小写）：newlib 的 strcasestr 需要 _GNU_SOURCE，这里自己写一份 */
static bool contains_nocase(const char *hay, const char *needle)
{
    if (hay == NULL || needle == NULL || *needle == '\0') {
        return false;
    }
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p != '\0'; p++) {
        if (strncasecmp(p, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

/** 在缓冲区里找 JPEG 的 SOI 标记（FF D8 FF）：不同实现给的 APIC 起点不一致 */
static size_t find_jpeg_soi(const uint8_t *buf, size_t len)
{
    for (size_t i = 0; i + 2 < len; i++) {
        if (buf[i] == 0xFF && buf[i + 1] == 0xD8 && buf[i + 2] == 0xFF) {
            return i;
        }
    }
    return len; /* 找不到（多半是 PNG/WebP 冒充 jpeg）→ 越界偏移，上层按失败处理 */
}

/* ------------------------------------------------------------------ */
/* 兜底 1：同目录封面文件                                              */
/* ------------------------------------------------------------------ */

/* 候选基名：照参考项目的命名习惯（英文小写比较，文件名不分大小写匹配） */
static const char *const k_cover_names[] = {
    "cover", "folder", "front", "album", "albumart", "artwork", "封面",
};
static const char *const k_cover_exts[] = {"jpg", "jpeg"};

#define COVER_ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/** 扩展名是不是 JPEG（大小写不敏感） */
static bool is_jpeg_name(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (dot == NULL || dot[1] == '\0') {
        return false;
    }
    for (size_t i = 0; i < COVER_ARRAY_LEN(k_cover_exts); i++) {
        if (strcasecmp(dot + 1, k_cover_exts[i]) == 0) {
            return true;
        }
    }
    return false;
}

/** 文件名（去掉扩展名）是不是封面基名之一 */
static bool is_cover_basename(const char *name)
{
    char stem[64];
    size_t n = 0;
    while (name[n] != '\0' && name[n] != '.' && n + 1 < sizeof(stem)) {
        stem[n] = name[n];
        n++;
    }
    stem[n] = '\0';
    for (size_t i = 0; i < COVER_ARRAY_LEN(k_cover_names); i++) {
        if (strcasecmp(stem, k_cover_names[i]) == 0) {
            return true;
        }
    }
    return false;
}

/**
 * 读一个图片文件进 s_jpeg，并把 s_jpeg_off 定位到 JPEG SOI
 *
 * @return true 表示确实是能交给硬件解码的 JPEG
 */
static bool load_jpeg_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return false;
    }
    struct stat st;
    if (fstat(fileno(f), &st) != 0 || st.st_size <= 0) {
        fclose(f);
        return false;
    }
    if ((size_t)st.st_size > COVER_JPEG_MAX) {
        ESP_LOGW(TAG, "封面文件 %s 太大（%d 字节），跳过", path, (int)st.st_size);
        fclose(f);
        return false;
    }
    size_t n = fread(s_jpeg, 1, (size_t)st.st_size, f);
    fclose(f);
    if (n == 0) {
        return false;
    }
    s_jpeg_len = n;
    s_jpeg_off = find_jpeg_soi(s_jpeg, n);
    if (s_jpeg_off >= s_jpeg_len) {
        ESP_LOGW(TAG, "%s 不是 JPEG（缺少 SOI），跳过", path);
        s_jpeg_len = 0;
        return false;
    }
    return true;
}

/**
 * 在当前曲目所在目录里找封面文件
 *
 * 顺序照参考项目：先认命名（cover/folder/front/album/...），
 * 名字都不匹配时，只有目录里**恰好一张** JPEG 才用它（避免乱猜）。
 *
 * @return true 表示已把图片读进 s_jpeg
 */
static bool try_dir_cover(void)
{
    if (s_track_path[0] == '\0') {
        return false;
    }
    const char *slash = strrchr(s_track_path, '/');
    if (slash == NULL) {
        return false;
    }
    char dir[COVER_PATH_LEN];
    size_t dlen = (size_t)(slash - s_track_path);
    if (dlen == 0 || dlen + 1 > sizeof(dir)) {
        return false;
    }
    memcpy(dir, s_track_path, dlen);
    dir[dlen] = '\0';

    char cand[COVER_PATH_LEN * 2];
    /* 1. 命名匹配 */
    for (size_t i = 0; i < COVER_ARRAY_LEN(k_cover_names); i++) {
        for (size_t j = 0; j < COVER_ARRAY_LEN(k_cover_exts); j++) {
            snprintf(cand, sizeof(cand), "%s/%s.%s", dir, k_cover_names[i], k_cover_exts[j]);
            if (load_jpeg_file(cand)) {
                ESP_LOGI(TAG, "使用同目录封面文件：%s", cand);
                return true;
            }
        }
    }

    /* 2. 目录里恰好一张 JPEG 时用它 */
    DIR *d = opendir(dir);
    if (d == NULL) {
        return false;
    }
    char only[COVER_PATH_LEN * 2];
    char base[80]; /* readdir 的 d_name 是 256 字节，先截短到我们需要的长度 */
    int jpeg_count = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!is_jpeg_name(ent->d_name) || is_cover_basename(ent->d_name)) {
            continue; /* 命名匹配的上面已经试过了 */
        }
        jpeg_count++;
        if (jpeg_count == 1) {
            size_t bn = 0;
            while (ent->d_name[bn] != '\0' && bn + 1 < sizeof(base)) {
                base[bn] = ent->d_name[bn];
                bn++;
            }
            base[bn] = '\0';
            snprintf(only, sizeof(only), "%s/%s", dir, base);
        }
    }
    closedir(d);

    if (jpeg_count == 1 && load_jpeg_file(only)) {
        ESP_LOGI(TAG, "使用目录里唯一的图片：%s", only);
        return true;
    }
    if (jpeg_count > 1) {
        ESP_LOGI(TAG, "%s 里有 %d 张图片但没有命名匹配的封面，不猜", dir, jpeg_count);
    }
    return false;
}

/**
 * 兜底 2：内置占位封面
 *
 * 一段深色竖向渐变（#101826 → #1B2A3D），比纯黑底多一点层次；
 * 上面还压着 50% 黑色蒙版，所以只要不刺眼就够，不需要美术资源。
 */
static void show_placeholder(void)
{
    /* 一律画在备用缓冲里，画完一次性换上：首张也不会出现"半张图"的中间态 */
    uint8_t *dst = s_work;
    for (int y = 0; y < COVER_SIZE; y++) {
        const uint32_t r = 0x10u + (uint32_t)(0x1B - 0x10) * (uint32_t)y / (COVER_SIZE - 1);
        const uint32_t g = 0x18u + (uint32_t)(0x2A - 0x18) * (uint32_t)y / (COVER_SIZE - 1);
        const uint32_t b = 0x26u + (uint32_t)(0x3D - 0x26) * (uint32_t)y / (COVER_SIZE - 1);
        const uint16_t v = (uint16_t)(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
        uint16_t *row = (uint16_t *)(dst + (size_t)y * COVER_STRIDE);
        for (int x = 0; x < COVER_SIZE; x++) {
            row[x] = v;
        }
    }
    commit_canvas();
    ESP_LOGI(TAG, "没有可用封面，显示内置渐变占位图");
}

/** 通用封面：把 s_work 填成卡上那张 nocover.jpg；不提交 */
static bool render_generic_into_work(void)
{
    if (s_generic_missing) {
        return false;
    }
    /* 已经解过一次：直接拷 423 KB（几毫秒），比重新解 JPEG（几十到几百毫秒）划算 */
    if (s_generic_ready) {
        memcpy(s_work, s_generic, COVER_BYTES);
        return true;
    }
    if (s_generic == NULL) {
        s_generic = (uint8_t *)heap_caps_aligned_alloc(64, COVER_ALLOC,
                                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_generic == NULL) {
        ESP_LOGW(TAG, "通用封面缓存分配失败，退回内置占位图");
        s_generic_missing = true;
        return false;
    }
    if (!load_jpeg_file(COVER_GENERIC_PATH)) {
        ESP_LOGW(TAG, "通用封面不可用：%s（退回内置占位图）", COVER_GENERIC_PATH);
        s_generic_missing = true;
        s_jpeg_len = 0;
        return false;
    }
    const bool ok = decode_jpeg_into(s_generic);
    s_jpeg_len = 0;
    if (!ok) {
        ESP_LOGW(TAG, "通用封面解码失败：%s（退回内置占位图）", COVER_GENERIC_PATH);
        s_generic_missing = true;
        return false;
    }
    s_generic_ready = true;
    ESP_LOGI(TAG, "通用封面已缓存：%s", COVER_GENERIC_PATH);
    memcpy(s_work, s_generic, COVER_BYTES);
    return true;
}

/** 通用封面：填好 s_work 后提交上屏 */
static bool try_generic_cover(void)
{
    if (!render_generic_into_work()) {
        return false;
    }
    commit_canvas();
    return true;
}

/** 懒创建软解句柄；返回 NULL 表示解码器不可用（此后一直不显示封面） */
static jpeg_dec_handle_t sw_decoder(void)
{
    if (s_dec != NULL) {
        return s_dec;
    }
    if (s_dec_broken) {
        return NULL;
    }

    /* 输出直接要 RGB565_LE：esp_new_jpeg 的 LE = 低字节在前的标准 RGB565，
       正是 LVGL 9 渲染缓冲的原生字节序（与硬件路径的 BGR 顺序等价）。 */
    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    cfg.scale.width = 0;    /* 不缩放，见上面那段实测注释 */
    cfg.scale.height = 0;
    cfg.clipper.width = 0;
    cfg.clipper.height = 0;
    cfg.rotate = JPEG_ROTATE_0D;
    cfg.block_enable = false;

    if (jpeg_dec_open(&cfg, &s_dec) != JPEG_ERR_OK) {
        ESP_LOGW(TAG, "软件 JPEG 解码器创建失败，封面将不再显示");
        s_dec = NULL;
        s_dec_broken = true;
        return NULL;
    }
    ESP_LOGI(TAG, "软件 JPEG 解码器就绪（esp_new_jpeg，输出 RGB565）");
    return s_dec;
}


/**
 * 把 s_work 画布一次性换成显示
 *
 * 新图先画在另一块缓冲里，拼完再一次挂上去，所以换图过程中用户看到的始终是
 * 上一张完整的封面，不会闪黑、也不会看到半张图；首张封面也走这条路 ——
 * 屏上此时是占位图/纯色底，换上去就是"一下子出现"，没有自上而下的阶梯感。
 */
/** 在 CPU0（LVGL 所在核）上丢掉一段 PSRAM 的 cache 行 */
static void invalidate_on_ui_core(void *arg)
{
    const uint8_t *addr = (const uint8_t *)arg;
    size_t bytes = (size_t)COVER_STRIDE * COVER_SIZE;
    bytes = (bytes + 63u) & ~(size_t)63u;
    esp_cache_msync((void *)addr, bytes, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
}

static void commit_canvas(void)
{
    if (s_work == NULL) {
        return;
    }
    /* 画布是本任务（CPU1）刚写满的：先把脏行回写到 PSRAM。 */
    esp_cache_msync(s_work, COVER_ALLOC, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    /* 关键一步：让 **CPU0** 丢掉这块地址的旧行。
       缓存是按核维护的，在 CPU1 上 msync 只清 CPU1 的 L1；LVGL 在 CPU0 上绘制，
       它 L1 里留着的还是上一轮用这块画布时读进来的老像素 —— 表现出来就是
       "封面不换"/"碎块"，而且过一会儿或整屏重绘后又自己好了（旧行被挤出）。
       所以这里用 esp_ipc 把 invalidate 送到 CPU0 去执行。 */
    esp_ipc_call_blocking(0, invalidate_on_ui_core, s_work);
    /* 每块画布有自己的常驻描述符（s_dsc[0]→buf_a、s_dsc[1]→buf_b），描述符只在
       cover_art_init() 里填一次，这里只决定"这次挂哪一块"。
       之所以要两个描述符而不是一个改 data 指针：lv_image_set_src() 收到的是同一个
       指针，LVGL 可能据此认为"源没变"，某些路径（含解码器/头信息缓存）会继续用
       旧状态；换成一个新的描述符地址就绝对不会被当成同一次设置。 */
    const int slot = (s_work == s_buf_b) ? 1 : 0;
    // Never hold the request mutex while waiting for LVGL.
    if (!lvgl_port_lock(0)) return;
    xSemaphoreTake(s_guard, portMAX_DELAY);
    if (s_job != s_epoch) {
        xSemaphoreGive(s_guard);
        lvgl_port_unlock();
        return;
    }
    s_track_has_cover = true;
    s_want_fallback = false;
    xSemaphoreGive(s_guard);
    uint8_t *prev = s_canvas;
    s_canvas = s_work;
    s_work = prev;
    s_visible = true;
    s_visible_slot = slot;
    s_cover_gen++; /* 屏上换了一张新图：模糊图此刻还没跟上，界面会先拿原图顶着 */
    player_ui_set_cover(&s_dsc[slot]);
    lvgl_port_unlock();
    ESP_LOGI(TAG, "封面已上屏：第 %d 块画布（%p）", slot, (void *)s_canvas);
}

/** 把一个常驻描述符填成"460x460 RGB565"，data 指向指定缓冲 */
static void fill_descriptor(lv_image_dsc_t *d, uint8_t *data)
{
    memset(d, 0, sizeof(*d));
    d->header.cf = LV_IMG_CF_TRUE_COLOR;
    d->header.w = COVER_SIZE;
    d->header.h = COVER_SIZE;
    d->data_size = COVER_BYTES;
    d->data = data;
}

/**
 * 中心裁方 + 最近邻缩放到 460x460
 *
 * 列方向查表、行方向每行只算一次：原来是每个像素两次整数除法（460×460 次，
 * 在 PSRAM 带宽之外白花十几毫秒），直接表现就是封面出现得慢。
 *
 * @param pix    解出的紧凑 RGB565 像素（每行 width*2 字节）
 * @param width  源图宽
 * @param height 源图高
 * @param dst    目标画布（一律先画在 s_work 上，画完 commit_canvas() 一次换上）
 */
static void blit_scaled(const uint8_t *pix, int width, int height, uint8_t *dst)
{
    const int side = (width < height) ? width : height;
    const int ox = (width - side) / 2;
    const int oy = (height - side) / 2;
    const uint16_t *src = (const uint16_t *)pix;

    /* 列映射与源图尺寸相关，同一批像素只算一次 */
    static uint16_t s_sx[COVER_SIZE];
    for (int dx = 0; dx < COVER_SIZE; dx++) {
        s_sx[dx] = (uint16_t)(ox + dx * side / COVER_SIZE);
    }

    for (int dy = 0; dy < COVER_SIZE; dy++) {
        const int sy = oy + dy * side / COVER_SIZE;
        const uint16_t *src_row = src + (size_t)sy * (size_t)width;
        uint16_t *dst_row = (uint16_t *)(dst + (size_t)dy * COVER_STRIDE);

        for (int dx = 0; dx < COVER_SIZE; dx++) {
            dst_row[dx] = src_row[s_sx[dx]];
        }
    }
}

/** 把 s_jpeg 里的当前图解码并裁方缩放写进 dst；不提交 */
static bool decode_jpeg_into(uint8_t *dst)
{
    if (s_jpeg_len <= s_jpeg_off || dst == NULL || s_canvas == NULL) {
        ESP_LOGW(TAG, "没有可用的封面数据（len=%u off=%u）", (unsigned)s_jpeg_len,
                 (unsigned)s_jpeg_off);
        return false;
    }

    /* 1. 先用"不缩放"的句柄读文件头：头里的尺寸永远是原图尺寸，与句柄怎么配无关 */
    jpeg_dec_handle_t dec = sw_decoder();
    if (dec == NULL) {
        return false;
    }

    jpeg_dec_io_t io = {0};
    io.inbuf = s_jpeg + s_jpeg_off;
    io.inbuf_len = (int)(s_jpeg_len - s_jpeg_off);
    io.inbuf_remain = 0;

    jpeg_dec_header_info_t info = {0};
    if (jpeg_dec_parse_header(dec, &io, &info) != JPEG_ERR_OK || info.width == 0 ||
        info.height == 0) {
        ESP_LOGW(TAG, "封面头部解析失败（%u 字节）", (unsigned)io.inbuf_len);
        return false;
    }
    if (info.width > COVER_MAX_DIM || info.height > COVER_MAX_DIM) {
        ESP_LOGW(TAG, "封面尺寸 %ux%u 超过 %d 上限，交给兜底链", (unsigned)info.width,
                 (unsigned)info.height, COVER_MAX_DIM);
        return false;
    }

    /* 2. 输出缓冲按解码器算出的实际字节数申请（w*h*2），16 字节对齐；优先 PSRAM，
          PSRAM 不足时退回内部 RAM。2048² 时这里是 8 MB，PSRAM 够用。 */
    int outbuf_len = 0;
    if (jpeg_dec_get_outbuf_len(dec, &outbuf_len) != JPEG_ERR_OK || outbuf_len <= 0) {
        ESP_LOGW(TAG, "取输出缓冲大小失败");
        return false;
    }
    uint8_t *pix = (uint8_t *)heap_caps_aligned_alloc(16, (size_t)outbuf_len,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (pix == NULL) {
        pix = (uint8_t *)heap_caps_aligned_alloc(16, (size_t)outbuf_len, MALLOC_CAP_8BIT);
    }
    if (pix == NULL) {
        ESP_LOGW(TAG, "输出缓冲申请失败（%d 字节）", outbuf_len);
        return false;
    }

    /* 3. 整张解出来：块模式一次 8/16 行，这里不需要（我们要先裁方再缩放，
          逐块拼反而更麻烦，且一次解完的临时缓冲省下逐块复制）。
          实测：500² 108 ms、800² 223 ms、2048² 1033 ms（PSRAM 带宽受限）。 */
    io.outbuf = pix;
    io.out_size = outbuf_len;
    const int64_t t_dec = esp_timer_get_time();
    const jpeg_error_t jerr = jpeg_dec_process(dec, &io);
    if (jerr != JPEG_ERR_OK) {
        ESP_LOGW(TAG, "软件解码失败（%d），本张封面跳过", (int)jerr);
        free(pix);
        return false;
    }
    const int64_t t_blit = esp_timer_get_time();

    /* 单一路径：一律先拼到备用画布，拼完整块换上
       （首张也一样 —— 逐带揭幕会让封面"一格一格长下来"，用户明确不要这个效果） */
    blit_scaled(pix, (int)info.width, (int)info.height, dst);
    const int64_t t_commit = esp_timer_get_time();

    ESP_LOGI(TAG, "封面 %ux%u 解码完成：解码 %lld ms / 缩放 %lld ms",
             (unsigned)info.width, (unsigned)info.height, (long long)((t_blit - t_dec) / 1000),
             (long long)((t_commit - t_blit) / 1000));
    free(pix);
    return true;
}

/** 解码当前 s_jpeg 到备用画布并提交上屏 */
static bool decode_current(void)
{
    if (!decode_jpeg_into(s_work)) {
        return false;
    }
    commit_canvas();
    return true;
}

/** 封面任务：收到信号就解一张，没有就等 */
/**
 * @brief 拼"预渲染文件"路径：<曲目目录>/.cover/<文件名>.raw
 * @return false 表示当前没有曲目路径
 */
static bool build_raw_path(char *out, size_t out_len)
{
    if (s_track_path[0] == '\0') {
        return false;
    }
    const char *slash = strrchr(s_track_path, '/');
    const char *base = (slash != NULL) ? slash + 1 : s_track_path;
    const size_t dlen = (slash != NULL) ? (size_t)(slash - s_track_path) : 0;
    if (dlen == 0) {
        return false;
    }
    int n = snprintf(out, out_len, "%.*s" COVER_RAW_SUBDIR "/%s" COVER_RAW_EXT, (int)dlen, s_track_path,
                     base);
    return n > 0 && (size_t)n < out_len;
}

/**
 * @brief 尝试用预渲染文件直接铺满画布
 *
 * 读 423,200 字节进"拼装用"那块画布（首张时就是显示画布），成功就一次性换上去。
 * 失败（文件不存在/长度不对）就返回 false，让上层的 JPEG 解码路径接手。
 */
static bool load_raw_canvas(void)
{
    char path[COVER_PATH_LEN + 32];
    if (!build_raw_path(path, sizeof(path))) {
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (!f && !strncmp(s_track_path, CONFIG_ONLINE_CACHE_DIR "/", sizeof(CONFIG_ONLINE_CACHE_DIR))) {
        const char *slash = strrchr(s_track_path,'/');
        if (slash) {
            snprintf(path,sizeof(path),"%.*s/cover.rgb",(int)(slash-s_track_path),s_track_path);
            f = fopen(path,"rb");
        }
    }
    if (!f) return false;
    uint8_t *dst = s_work;
    const size_t got = fread(dst, 1, COVER_BYTES, f);
    /* 多读一字节确认文件长度正好 */
    const int extra = fgetc(f);
    fclose(f);
    if (got != COVER_BYTES || extra != EOF) {
        ESP_LOGW(TAG, "预渲染文件长度不对，忽略：%s（%u 字节）", path, (unsigned)got);
        return false;
    }
    commit_canvas();
    ESP_LOGI(TAG, "封面直接取自预渲染文件：%s", path);
    return true;
}

static void cover_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_wake, portMAX_DELAY);
        xSemaphoreTake(s_guard, portMAX_DELAY);
        s_job = s_epoch;
        strlcpy(s_track_path, s_next_path, sizeof(s_track_path));
        bool raw = s_raw_pending;
        s_raw_pending = false;
        xSemaphoreGive(s_guard);

        if (raw && load_raw_canvas()) {
            xSemaphoreTake(s_guard, portMAX_DELAY);
            if (s_job == s_epoch) {
                s_raw_hit = true;
                free(s_pending);
                s_pending = NULL;
            }
            xSemaphoreGive(s_guard);
            continue;
        }

        xSemaphoreTake(s_guard, portMAX_DELAY);
        if (s_job == s_epoch && s_pending && s_jpeg_weak) {
            xSemaphoreGive(s_guard);
            xSemaphoreTake(s_wake, pdMS_TO_TICKS(COVER_WEAK_GRACE_MS));
            xSemaphoreTake(s_guard, portMAX_DELAY);
        }
        if (s_job != s_epoch) {
            // The grace wait may have consumed the next track's wakeup.
            xSemaphoreGive(s_guard);
            xSemaphoreGive(s_wake);
            continue;
        }
        uint8_t *image = s_pending;
        size_t length = s_pending_len;
        s_pending = NULL;
        bool fallback = s_want_fallback;
        s_want_fallback = false;
        xSemaphoreGive(s_guard);

        if (image) {
            uint8_t *scratch = s_jpeg;
            s_jpeg = image;
            s_jpeg_len = length;
            s_jpeg_off = 0;
            bool ok = decode_current();
            s_jpeg = scratch;
            s_jpeg_len = 0;
            free(image);
            if (ok) continue;
            // Decode failure must run fallback immediately, without another wakeup.
            fallback = true;
        }
        if (!fallback) continue;
        xSemaphoreTake(s_guard, portMAX_DELAY);
        bool current = s_job == s_epoch && !s_pending;
        xSemaphoreGive(s_guard);
        if (!current) continue;
        if (try_dir_cover() && decode_current()) continue;
        if (!try_generic_cover()) show_placeholder();
    }
}

const lv_image_dsc_t *cover_art_get_cover_dsc(void)
{
    return s_visible ? &s_dsc[s_visible_slot] : NULL;
}

/**
 * 封面代数：每换上一张新封面就 +1
 *
 * 界面靠它判断"屏上这张图是不是换过了"，比逐次比较指针更可靠
 * （双画布会来回复用同一块内存，指针可能一样）。
 */
uint32_t cover_art_get_cover_gen(void)
{
    return s_cover_gen;
}

esp_err_t cover_art_init(void)
{
    if (s_canvas != NULL) {
        return ESP_OK;
    }
    s_generic_missing = false; /* 重新初始化时再给通用封面一次机会（可能刚插上卡） */

    /* 两块画布：一块在屏上显示，另一块给新封面拼装用（拼完一次性换上去）。
       460x460 RGB565 每块 423200 字节，两块共约 826 KB，16 MB PSRAM 完全够。
       按 64 字节对齐分配：解码在 CPU1、绘制在 CPU0，跨核 flush/invalidate 必须落在整条 cache 行上。 */
    s_buf_a = (uint8_t *)heap_caps_aligned_alloc(64, COVER_ALLOC, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_buf_b = (uint8_t *)heap_caps_aligned_alloc(64, COVER_ALLOC, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_jpeg = (uint8_t *)heap_caps_malloc(COVER_JPEG_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_buf_a == NULL || s_buf_b == NULL || s_jpeg == NULL) {
        ESP_LOGE(TAG, "PSRAM 不足：画布/JPEG 缓冲分配失败");
        return ESP_ERR_NO_MEM;
    }
    s_canvas = s_buf_a;
    s_work = s_buf_b;
    /* 两个描述符在这里各填一次，一辈子不用再改：LVGL 只存指针，
       之后换封面只是换个描述符地址，绝对不会读到被清零的图头 */
    fill_descriptor(&s_dsc[0], s_buf_a);
    fill_descriptor(&s_dsc[1], s_buf_b);
    s_visible_slot = 0;

    s_guard = xSemaphoreCreateMutex();
    if (!s_guard) return ESP_ERR_NO_MEM;
    s_wake = xSemaphoreCreateBinary();
    if (s_wake == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCoreWithCaps(cover_task, "cover", COVER_TASK_STACK, NULL, COVER_TASK_PRIO,
                                        &s_task, COVER_TASK_CORE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "封面解码就绪（460x460 RGB565 双画布 %d 字节 x2 在 PSRAM，esp_new_jpeg 软解）",
             COVER_BYTES);
    return ESP_OK;
}

void cover_art_on_meta(void *user, const espaudiocore_meta_t *meta)
{
    /* 已经用上预渲染文件：内嵌封面不用再解一遍（省一次 100~1000ms 解码） */
    if (!s_task) return;
    (void)user;
    if (meta == NULL || meta->data == NULL || meta->len == 0) {
        return;
    }
    if (!meta->is_binary) {
        return; /* 文本帧（标题/艺术家/专辑）与封面无关 */
    }
    /* 只认 JPEG：PNG/WebP 内嵌封面这里不解，记日志后交给上层兜底
       （同目录封面 → 内置占位图），而不是让背景一直空着。 */
    if (meta->mime == NULL || (!contains_nocase(meta->mime, "jpeg") &&
                              !contains_nocase(meta->mime, "jpg"))) {
        ESP_LOGI(TAG, "内嵌封面不是 JPEG（mime=%s, %u 字节），将回退到目录封面/占位图",
                 meta->mime ? meta->mime : "(空)", (unsigned)meta->len);
        return;
    }
    if (meta->len > COVER_JPEG_MAX) {
        ESP_LOGW(TAG, "封面过大（%u 字节 > %d），将回退到目录封面/占位图", (unsigned)meta->len,
                 COVER_JPEG_MAX);
        return;
    }
    /* 这里是解码任务上下文（回调里不能阻塞），只做一次 memcpy 就唤醒自己的任务 */
    xSemaphoreTake(s_guard, portMAX_DELAY);
    unsigned epoch = s_epoch;
    bool skip = s_raw_hit;
    xSemaphoreGive(s_guard);
    if (skip) return;
    size_t off = find_jpeg_soi((const uint8_t *)meta->data, meta->len);
    if (off >= meta->len) return;
    size_t len = meta->len - off;
    uint8_t *copy = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return;
    memcpy(copy, (const uint8_t *)meta->data + off, len);
    bool weak = meta->pic_type >= 0 && meta->pic_type != 3;
    xSemaphoreTake(s_guard, portMAX_DELAY);
    if (epoch != s_epoch || s_raw_hit || (weak && (s_track_has_cover || (s_pending && !s_jpeg_weak)))) {
        xSemaphoreGive(s_guard);
        free(copy);
        return;
    }
    free(s_pending);
    s_pending = copy;
    s_pending_len = len;
    s_jpeg_weak = weak;
    xSemaphoreGive(s_guard);
    xSemaphoreGive(s_wake);
}

static void reset_request(const char *path)
{
    if (!s_task) return;
    xSemaphoreTake(s_guard, portMAX_DELAY);
    ++s_epoch;
    free(s_pending);
    s_pending = NULL;
    s_track_has_cover = s_want_fallback = s_raw_hit = false;
    strlcpy(s_next_path, path ? path : "", sizeof(s_next_path));
    s_raw_pending = s_next_path[0] != 0;
    xSemaphoreGive(s_guard);
    if (path) xSemaphoreGive(s_wake);
}

void cover_art_set_track(const char *path)
{
    reset_request(path);
}

void cover_art_fallback(void)
{
    if (!s_task) return;
    xSemaphoreTake(s_guard, portMAX_DELAY);
    s_want_fallback = !s_track_has_cover;
    xSemaphoreGive(s_guard);
    xSemaphoreGive(s_wake);
}

bool cover_art_has_cover(void)
{
    if (!s_task) return false;
    xSemaphoreTake(s_guard, portMAX_DELAY);
    bool ready = s_track_has_cover;
    xSemaphoreGive(s_guard);
    return ready;
}

void cover_art_clear(void)
{
    reset_request(NULL);
}
