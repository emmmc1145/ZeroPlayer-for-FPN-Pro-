import io

P = r"C:\Users\sunyu\Documents\ESP32-s31\main\core\music\cover_art.c"
s = io.open(P, "r", encoding="utf-8", newline="").read()
nl = "\r\n" if "\r\n" in s else "\n"


def patch(old, new, count=1):
    global s
    o = old.replace("\n", nl)
    n = new.replace("\n", nl)
    if o not in s:
        raise SystemExit("anchor missing:\n" + old[:80])
    s = s.replace(o, n, count)


# 1) 常量
patch(
    "#define COVER_WEAK_GRACE_MS 300",
    "#define COVER_WEAK_GRACE_MS 300\n\n"
    "/* 扫描时预渲染的 460x460 RGB565 原始像素放在 <music>/.cover/<文件名>.raw，\n"
    "   播放时直接读进来就能上屏，不必再解 JPEG、不必再缩放。 */\n"
    "#define COVER_RAW_SUBDIR \"/.cover\"\n"
    "#define COVER_RAW_EXT    \".raw\"",
)

# 2) 静态量
patch(
    "static char s_track_path[COVER_PATH_LEN]; /* 当前曲目路径，用于找同目录封面 */",
    "static char s_track_path[COVER_PATH_LEN]; /* 当前曲目路径，用于找同目录封面 */\n"
    "static bool s_raw_pending;                /* 本曲目待尝试预渲染文件 */\n"
    "static bool s_raw_hit;                    /* 本曲目已用上预渲染文件（内嵌图就忽略） */",
)

# 3) 在 cover_task 之前插入两个函数
helpers = '''/**
 * @brief 拼"预渲染文件"路径：<曲目目录>/.cover/<文件名>.raw
 * @return false 表示当前没有曲目路径
 */
static bool build_raw_path(char *out, size_t out_len)
{
    if (s_track_path[0] == '\\0') {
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
    if (f == NULL) {
        return false;
    }
    uint8_t *dst = s_visible ? s_work : s_canvas;
    const size_t got = fread(dst, 1, COVER_BYTES, f);
    /* 多读一字节确认文件长度正好 */
    const int extra = fgetc(f);
    fclose(f);
    if (got != COVER_BYTES || extra != EOF) {
        ESP_LOGW(TAG, "预渲染文件长度不对，忽略：%s（%u 字节）", path, (unsigned)got);
        return false;
    }
    if (s_visible) {
        commit_canvas();
    } else {
        show_first(false);
    }
    ESP_LOGI(TAG, "封面直接取自预渲染文件：%s", path);
    return true;
}

'''
patch("static void cover_task(void *arg)", helpers + "static void cover_task(void *arg)")

# 4) cover_task 顶部处理 raw
patch(
    """        if (xSemaphoreTake(s_wake, portMAX_DELAY) != pdTRUE) {
            continue;
        }
""",
    """        if (xSemaphoreTake(s_wake, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        /* 换歌后第一件事：先试预渲染文件（fread + memcpy，几十毫秒）。
           命中就不再等内嵌封面，后面的 on_meta 也会被忽略。 */
        if (s_raw_pending) {
            s_raw_pending = false;
            if (load_raw_canvas()) {
                s_raw_hit = true;
                s_track_has_cover = true;
                s_want_fallback = false;
                s_jpeg_len = 0;
                s_jpeg_weak = false;
                continue;
            }
            s_raw_hit = false;
        }
""",
)

# 5) set_track 里加 pending + 唤醒
patch(
    """    s_track_path[n] = '\\0';
}""",
    """    s_track_path[n] = '\\0';
    /* 换歌：本曲目先试预渲染文件（封面任务会立刻被唤醒去读） */
    s_raw_pending = true;
    s_raw_hit = false;
    if (s_wake != NULL) {
        xSemaphoreGive(s_wake);
    }
}""",
)

# 6) clear 里清掉 raw 状态
patch(
    """    s_jpeg_len = 0;
    s_jpeg_weak = false;
    s_want_fallback = false;
    s_track_has_cover = false;""",
    """    s_jpeg_len = 0;
    s_jpeg_weak = false;
    s_want_fallback = false;
    s_track_has_cover = false;
    s_raw_pending = false;
    s_raw_hit = false;""",
)

io.open(P, "w", encoding="utf-8", newline="").write(s)
print("ok")
