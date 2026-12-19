/**
 * @file cover_extract.c
 * @brief 内嵌封面提取（ID3v2 / FLAC PICTURE）与"预渲染"导出
 *
 * 两条路都先从文件头里定位内嵌 JPEG（最多读 COVER_EXTRACT_SCAN_MAX 字节），区别是输出：
 *   - cover_extract_to_file()：原样写出 .jpg，体积小、方便在电脑上看；
 *   - cover_render_raw()：用 esp_new_jpeg 解成像素，中心裁方 + 缩放到 460x460、
 *     写成 RGB565 原始像素（423,200 B）。播放页读它就是一次 fread + memcpy，
 *     不用再解码、不用再缩放，切歌时封面出图从上百毫秒降到几十毫秒。
 *
 * 不走 espaudiocore —— 那要真解码一遍音频且是一次性会话，扫 64 首代价太大。
 */
#include "core/music/cover_extract.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"

static const char *TAG = "cover_extract";

/* 头部扫描上限：常见封面嵌在 1MB 以内，留一倍余量 */
#define COVER_EXTRACT_SCAN_MAX (2 * 1024 * 1024)

/* 拿到的封面数据最多这么大（与 cover_art 的上限一致） */
#define COVER_EXTRACT_MAX (2 * 1024 * 1024)

/* 预渲染目标尺寸：与播放页画布一致（460x460 RGB565，stride 920） */
#define COVER_RENDER_SIZE   460
#define COVER_RENDER_STRIDE (COVER_RENDER_SIZE * 2)
#define COVER_RENDER_BYTES  (COVER_RENDER_STRIDE * COVER_RENDER_SIZE)

/* ============================ 标签解析 ============================ */

/** 每帧 7 字节的"同步安全整数"（ID3v2 tag size 用） */
static uint32_t syncsafe(const uint8_t *p)
{
    return ((uint32_t)(p[0] & 0x7F) << 21) | ((uint32_t)(p[1] & 0x7F) << 14) |
           ((uint32_t)(p[2] & 0x7F) << 7) | (uint32_t)(p[3] & 0x7F);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t be24(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

/**
 * @brief 在 ID3v2 标签里定位 APIC（v2.3/2.4）或 PIC（v2.2）
 * @param out_ptr 指向标签缓冲内部的图片起点（调用方负责缓冲生命周期）
 */
static esp_err_t id3_locate(const uint8_t *buf, size_t n, const uint8_t **out_ptr, size_t *out_len)
{
    if (n < 10 || memcmp(buf, "ID3", 3) != 0) {
        return ESP_ERR_NOT_FOUND;
    }
    uint8_t major = buf[3];
    uint8_t flags = buf[5];
    uint32_t tag_size = syncsafe(buf + 6);
    size_t tag_end = 10 + (size_t)tag_size;
    if (tag_end > n) {
        tag_end = n; /* 标签被截断：能解析多少算多少 */
    }

    size_t pos = 10;
    if (major >= 3 && (flags & 0x40)) {
        if (pos + 4 > tag_end) {
            return ESP_ERR_NOT_FOUND;
        }
        uint32_t ext = (major == 4) ? syncsafe(buf + pos) : be32(buf + pos);
        pos += (major == 4) ? (size_t)ext : (size_t)ext + 4;
    }

    while (major >= 3 && pos + 10 <= tag_end) {
        const uint8_t *hdr = buf + pos;
        if (hdr[0] == 0) {
            break; /* 填充区 */
        }
        char id[5] = {(char)hdr[0], (char)hdr[1], (char)hdr[2], (char)hdr[3], '\0'};
        uint32_t fsize = (major == 4) ? syncsafe(hdr + 4) : be32(hdr + 4);
        if (fsize == 0 || pos + 10 + fsize > tag_end) {
            break;
        }
        const uint8_t *body = hdr + 10;
        if (strcmp(id, "APIC") == 0 && fsize > 4) {
            size_t p = 1; /* 跳过文本编码字节 */
            while (p < fsize && body[p] != '\0') {
                p++;
            }
            if (p + 2 >= fsize) {
                return ESP_ERR_NOT_FOUND;
            }
            uint8_t pic_type = body[p + 1];
            p += 2;
            uint8_t enc = body[0];
            if (enc == 1 || enc == 2) {
                while (p + 1 < fsize && !(body[p] == 0 && body[p + 1] == 0)) {
                    p += 2;
                }
                p += 2;
            } else {
                while (p < fsize && body[p] != '\0') {
                    p++;
                }
                p += 1;
            }
            if (p >= fsize) {
                return ESP_ERR_NOT_FOUND;
            }
            size_t img_len = fsize - p;
            if (img_len > COVER_EXTRACT_MAX) {
                img_len = COVER_EXTRACT_MAX;
            }
            if (img_len >= 3 && body[p] == 0xFF && body[p + 1] == 0xD8) {
                ESP_LOGD(TAG, "APIC：类型 %u，图片 %u 字节", pic_type, (unsigned)img_len);
                *out_ptr = body + p;
                *out_len = img_len;
                return ESP_OK;
            }
            return ESP_ERR_NOT_FOUND;
        }
        pos += 10 + fsize;
    }

    /* v2.2：3 字节 ID + 3 字节长度 */
    if (major == 2) {
        size_t p = 10;
        while (p + 6 <= tag_end) {
            const uint8_t *hdr = buf + p;
            if (hdr[0] == 0) {
                break;
            }
            char id[4] = {(char)hdr[0], (char)hdr[1], (char)hdr[2], '\0'};
            uint32_t fsize = be24(hdr + 3);
            if (fsize == 0 || p + 6 + fsize > tag_end) {
                break;
            }
            if (strcmp(id, "PIC") == 0 && fsize > 4) {
                const uint8_t *body = hdr + 6;
                size_t q = 1 + 3; /* 编码 + 3 字节图片格式 */
                q += 1;           /* 图片类型 */
                while (q < fsize && body[q] != '\0') {
                    q++;
                }
                q += 1;
                if (q < fsize && fsize - q >= 3 && body[q] == 0xFF && body[q + 1] == 0xD8) {
                    *out_ptr = body + q;
                    *out_len = fsize - q;
                    return ESP_OK;
                }
                return ESP_ERR_NOT_FOUND;
            }
            p += 6 + fsize;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

/**
 * @brief 在 FLAC 的 PICTURE 块（type 6）里定位图片
 */
static esp_err_t flac_locate(const uint8_t *buf, size_t n, const uint8_t **out_ptr, size_t *out_len)
{
    if (n < 8 || memcmp(buf, "fLaC", 4) != 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    size_t pos = 4;
    while (pos + 4 <= n) {
        const uint8_t *hdr = buf + pos;
        bool last = (hdr[0] & 0x80) != 0;
        uint8_t type = hdr[0] & 0x7F;
        uint32_t len = be24(hdr + 1);
        pos += 4;
        if (pos + len > n) {
            return ESP_ERR_NOT_FOUND;
        }
        if (type == 6 && len > 32) {
            const uint8_t *p = buf + pos;
            uint32_t pic_type = be32(p);
            uint32_t mime_len = be32(p + 4);
            if (8 + mime_len + 4 > len) {
                return ESP_ERR_NOT_FOUND;
            }
            const uint8_t *mime = p + 8;
            uint32_t desc_len = be32(p + 8 + mime_len);
            uint32_t off = 8 + mime_len + 4 + desc_len + 16; /* 跳过宽/高/色深/色数 */
            if (off + 4 > len) {
                return ESP_ERR_NOT_FOUND;
            }
            uint32_t img_len = be32(p + off);
            off += 4;
            if (off + img_len > len) {
                img_len = len - off;
            }
            if (img_len > COVER_EXTRACT_MAX) {
                img_len = COVER_EXTRACT_MAX;
            }
            const uint8_t *img = p + off;
            if (img_len >= 3 && img[0] == 0xFF && img[1] == 0xD8) {
                ESP_LOGD(TAG, "FLAC PICTURE：类型 %u，mime %.16s，图片 %u 字节", pic_type, mime,
                         (unsigned)img_len);
                *out_ptr = img;
                *out_len = img_len;
                return ESP_OK;
            }
            return ESP_ERR_NOT_FOUND;
        }
        if (last) {
            break;
        }
        pos += len;
    }
    return ESP_ERR_NOT_FOUND;
}

/** 在一段文件头里定位内嵌 JPEG */
static esp_err_t locate_jpeg(const uint8_t *buf, size_t n, const uint8_t **out_ptr, size_t *out_len)
{
    if (n >= 4 && memcmp(buf, "fLaC", 4) == 0) {
        return flac_locate(buf, n, out_ptr, out_len);
    }
    if (n >= 3 && memcmp(buf, "ID3", 3) == 0) {
        return id3_locate(buf, n, out_ptr, out_len);
    }
    if (n >= 3 && buf[0] == 0xFF && buf[1] == 0xD8) {
        *out_ptr = buf; /* 裸 JPEG（罕见） */
        *out_len = n > COVER_EXTRACT_MAX ? COVER_EXTRACT_MAX : n;
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

/** 把音频文件头读进 PSRAM 缓冲（返回缓冲与读到的字节数，失败返回 NULL） */
static uint8_t *read_head(const char *audio_path, size_t *out_n)
{
    FILE *f = fopen(audio_path, "rb");
    if (f == NULL) {
        return NULL;
    }
    uint8_t *buf = heap_caps_malloc(COVER_EXTRACT_SCAN_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = heap_caps_malloc(COVER_EXTRACT_SCAN_MAX, MALLOC_CAP_8BIT);
    }
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    *out_n = fread(buf, 1, COVER_EXTRACT_SCAN_MAX, f);
    fclose(f);
    return buf;
}

/** 把 [data, data+len) 原样写到 out_path */
static esp_err_t write_blob(const uint8_t *data, size_t len, const char *out_path)
{
    FILE *f = fopen(out_path, "wb");
    if (f == NULL) {
        ESP_LOGW(TAG, "打不开输出文件：%s", out_path);
        return ESP_FAIL;
    }
    size_t wrote = fwrite(data, 1, len, f);
    fclose(f);
    if (wrote != len) {
        ESP_LOGW(TAG, "写封面失败：期望 %u 字节，实际 %u", (unsigned)len, (unsigned)wrote);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t cover_extract_to_file(const char *audio_path, const char *out_path)
{
    if (audio_path == NULL || out_path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t n = 0;
    uint8_t *buf = read_head(audio_path, &n);
    if (buf == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    const uint8_t *img = NULL;
    size_t img_len = 0;
    esp_err_t err = locate_jpeg(buf, n, &img, &img_len);
    if (err == ESP_OK) {
        err = write_blob(img, img_len, out_path);
    }
    heap_caps_free(buf);
    return err;
}

/* ============================ 预渲染 ============================ */

/**
 * @brief 把解出来的 RGB565 图中心裁方、最近邻缩放到 460x460 并写到 out_path
 *
 * 与播放页 cover_art 里 blit_scaled() 的算法一致：取正方形中心区域再按整数步进取样。
 */
static esp_err_t write_render_raw(const uint16_t *pix, int w, int h, const char *out_path)
{
    const int side = (w < h) ? w : h;
    const int ox = (w - side) / 2;
    const int oy = (h - side) / 2;

    uint8_t *canvas = heap_caps_malloc(COVER_RENDER_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (canvas == NULL) {
        canvas = heap_caps_malloc(COVER_RENDER_BYTES, MALLOC_CAP_8BIT);
    }
    if (canvas == NULL) {
        return ESP_ERR_NO_MEM;
    }

    for (int dy = 0; dy < COVER_RENDER_SIZE; dy++) {
        const int sy = oy + dy * side / COVER_RENDER_SIZE;
        const uint16_t *src_row = pix + (size_t)sy * (size_t)w;
        uint16_t *dst_row = (uint16_t *)(canvas + (size_t)dy * COVER_RENDER_STRIDE);
        for (int dx = 0; dx < COVER_RENDER_SIZE; dx++) {
            const int sx = ox + dx * side / COVER_RENDER_SIZE;
            dst_row[dx] = src_row[sx];
        }
    }

    FILE *f = fopen(out_path, "wb");
    if (f == NULL) {
        heap_caps_free(canvas);
        return ESP_FAIL;
    }
    size_t wrote = fwrite(canvas, 1, COVER_RENDER_BYTES, f);
    fclose(f);
    heap_caps_free(canvas);
    if (wrote != COVER_RENDER_BYTES) {
        remove(out_path);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t cover_render_raw(const char *audio_path, const char *out_path)
{
    if (audio_path == NULL || out_path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t n = 0;
    uint8_t *buf = read_head(audio_path, &n);
    if (buf == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    const uint8_t *img = NULL;
    size_t img_len = 0;
    esp_err_t err = locate_jpeg(buf, n, &img, &img_len);
    if (err != ESP_OK) {
        heap_caps_free(buf);
        return err;
    }

    /* 解码：输出小端 RGB565（与 LVGL / 画布字节序一致） */
    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    cfg.rotate = JPEG_ROTATE_0D;
    cfg.scale.width = 0;
    cfg.scale.height = 0;
    cfg.clipper.width = 0;
    cfg.clipper.height = 0;
    cfg.block_enable = false;

    jpeg_dec_handle_t dec = NULL;
    if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK || dec == NULL) {
        heap_caps_free(buf);
        return ESP_FAIL;
    }

    jpeg_dec_io_t io = {0};
    jpeg_dec_header_info_t info = {0};
    io.inbuf = (uint8_t *)img;
    io.inbuf_len = (int)img_len;
    io.inbuf_remain = (int)img_len;

    err = ESP_FAIL;
    if (jpeg_dec_parse_header(dec, &io, &info) == JPEG_ERR_OK) {
        int out_len = 0;
        if (jpeg_dec_get_outbuf_len(dec, &out_len) == JPEG_ERR_OK && out_len > 0) {
            uint16_t *pix = heap_caps_aligned_alloc(16, (size_t)out_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (pix == NULL) {
                pix = heap_caps_aligned_alloc(16, (size_t)out_len, MALLOC_CAP_8BIT);
            }
            if (pix != NULL) {
                io.outbuf = (uint8_t *)pix;
                io.out_size = out_len;
                if (jpeg_dec_process(dec, &io) == JPEG_ERR_OK) {
                    err = write_render_raw(pix, info.width, info.height, out_path);
                    if (err == ESP_OK) {
                        ESP_LOGD(TAG, "预渲染 %dx%d → 460x460", info.width, info.height);
                    }
                }
                heap_caps_free(pix);
            }
        }
    }
    jpeg_dec_close(dec);
    heap_caps_free(buf);
    return err;
}
