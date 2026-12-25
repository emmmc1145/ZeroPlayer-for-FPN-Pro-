/**
 * @file lyrics_ui.c
 * @brief 歌词页实现（见 lyrics_ui.h）
 *
 * 层次（从下往上）：背景图 → 顶部曲名 → 歌词窗口 → 底部进度条
 * 入口手势：控制页**左滑**进入（右滑是回退方向）；本页**右滑/下滑**返回。
 *
 * 为什么不用 LVGL 的 blur 样式：
 *   非 backdrop 模糊只糊"对象自己的内容"，等于每帧重算一遍 460x460，滚歌词扛不住；
 *   而 blur_backdrop 要采样"已经画进当前 layer 的内容"，我们是局部刷新，
 *   那块 buffer 里未必真有所属屏幕的内容，容易出现花屏/残影。
 */
#include "ui/lyrics_ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "core/music/cover_art.h"
#include "ui/lyrics_bg.h"
#include "ui/music_palette.h"
#include "core/music/lyrics.h"
#include "core/music/music_player.h"
#include "core/ui/font_ttf.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/lyrics_style.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "ui/player_ui.h"

static const char *TAG = "lyrics_ui";

#define SCR_W 460
#define SCR_H 460
/* 歌词滚动区的高度：故意比整屏小一圈。
 * 滚动一次是整块重绘（460×340×2 = 313KB）再经 QSPI 40MHz 传出去（约 16ms），
 * 用整屏 460×460 就是 21ms，动画每帧都赶不上 16ms 的刷新周期，看起来就"卡"。
 * 缩到 340 行高后一帧约 16ms，正好卡在刷新节奏上，滚起来是连续的。 */
#define LYRIC_BAND_TOP   72        /* 歌词窗口上沿：给顶部文件名留出距离 */
#define LYRIC_BAND_H     (SCR_H - LYRIC_BAND_TOP)
/* 窗口行数：只在内存里保留当前行附近这么多行，而不是整首 33 行。
 *
 * 关键不是"省内存"，而是**屏幕上下都要有字**：可视窗口 LYRIC_BAND_H 270 高、
 * 一行 26px 加行距 18 约 50px，屏内能露 5 行左右。窗口只留 5 行时，当前行一居中，
 * 上下各只剩 2 行 ≈ 100px，band 上下就会露出空白——看起来就是"后面的词不出现，
 * 等播到了才补上来"。这里留 11 行（上 3 下 7 起步，refill 时再滑），
 * 任何时候 band 之外都还有好几行垫着，视觉上永远不会看到空白。
 *
 * 为什么敢留 11 行：歌词字体是取模的位图字体（`font_lyrics_26`），填一行文字只是
 * 排版 + 拷指针，没有 FreeType 光栅化；早先 33 行一次建完要 4.2 秒是因为当时用
 * TTF 现场取模（一个字 8~10ms）。 */
#define LYRICS_UI_WINDOW 11
#define LYRICS_UI_HALF   3  /* 窗口从当前行往上留几行（其余都留在下面） */

#define COLOR_PAGE_BG    MUSIC_BG
#define COLOR_SCRIM      0x000000 /* 浅黑遮罩：只压一点亮度，封面还看得见 */
#define COLOR_TITLE      0xDCE6F2
#define COLOR_LYRIC_DIM  0x6C7686 /* 其它行：暗一档的实色，代替原来的 60% 透明 */
#define COLOR_PROG_BG    0x2A3342
#define COLOR_PROG_FG    0x4CC2FF

#define SCRIM_OPA        LV_OPA_50
#define LYRIC_DIM_OPA    LV_OPA_COVER /* 非当前行不用半透明：改用更暗的实色。半透明字形每个像素都要做一次混合，明显更慢 */
#define LINE_GAP         34        /* 歌词行间距 */
#define TICK_MS          100       /* 跟随播放位置的刷新周期：200ms 时一行最多晚 200ms 才换，肉眼就是"慢半拍" */
#define LYRIC_LEAD_MS     200       /* 换行提前量：位置计数是"写进 I2S"而不是"已经响出来"，
                                       DMA 里还压着 8×511 帧 ≈85ms 的声音没放；再算上 TICK_MS 的采样延迟，
                                       这里提前 90ms 取下标，正好把两段时间抵掉。偏快/偏慢就调这个数 */
#define FADE_MS          110       /* 打开歌词页的淡入时长：短一点更"跟手" */
#define LINE_SCROLL_MS   150       /* 换行滚动到正中的时长：越短整块重绘的帧数越少 */
#define LYRIC_SLIDE_MS   180       /* 逐行滑动的时长：一行约 96px，180ms 内走完大约 4 帧 */

static lv_obj_t *s_page;
static lv_obj_t *s_band;                 /* 歌词可视窗口（340 高，裁剪） */
static lv_obj_t *s_col;                  /* 窗口里的整列歌词，靠移动它的 y 来"滚" */
static lv_obj_t *s_prog_fg;              /* 底部进度条（已播放部分） */
static lv_obj_t *s_no_lyric;             /* "暂无歌词"提示 */
static lv_obj_t *s_title;                /* 顶栏曲名（跑马灯） */
static char s_title_shown[96];           /* 顶栏当前已经显示的文字，用来判断要不要换 */
static lv_obj_t *s_lines[LYRICS_UI_WINDOW]; /* 只保留窗口内的 7 行，文字随播放进度换 */
static int s_win_start = -100000;           /* 窗口第一行对应整首歌词的第几行 */
static int s_fill_order[LYRICS_UI_WINDOW];  /* 逐行填充的顺序（从当前行向外） */
static int s_fill_step;

/* 字形预热的游标：正在预热哪一行、该行已处理到第几个字节 */
static int s_cur_slot = -1; /* 当前高亮在窗口里的槽位 */

#define LYRICS_UI_FILL_EDGE 2 /* 当前行离窗口边缘不到这么多行时才重排窗口（留够前瞻） */

static int s_line_cnt;
static int s_cur_idx = -1;
static lv_timer_t *s_tick;
static const lv_font_t *s_font;          /* 26px 歌词字体（位图，编进固件） */
static lv_obj_t *s_bg_img;                /* 背景图对象（画的是压暗位图） */
static uint8_t *s_bg_canvas;             /* 压暗后的 460x460 RGB565 位图（PSRAM，常驻复用） */
static lv_image_dsc_t s_bg_dsc;          /* 指向 s_bg_canvas 的常驻描述符 */
static uint32_t s_bg_built_gen = UINT32_MAX; /* 占位位图对应哪一代封面 */

static const lv_image_dsc_t *current_bg_src(void);
static const lv_image_dsc_t *build_bg_bitmap(void);

static lv_color_t s_highlight;
static uint32_t s_highlight_gen;

static float linear_channel(uint8_t value)
{
    float channel = value / 255.0f;
    return channel <= 0.04045f ? channel / 12.92f : powf((channel + 0.055f) / 1.055f, 2.4f);
}

static float luminance(lv_color32_t color)
{
    return 0.2126f * linear_channel(color.ch.red) + 0.7152f * linear_channel(color.ch.green) +
           0.0722f * linear_channel(color.ch.blue);
}

static float contrast_score(lv_color_t ink, const float *samples, int count)
{
    lv_color32_t color = { .full = lv_color_to32(ink) };
    float foreground = luminance(color) + 0.05f;
    float score = 0;
    for (int index = 0; index < count; ++index) {
        float background = samples[index] + 0.05f;
        float ratio = foreground > background ? foreground / background : background / foreground;
        score += ratio < 6.0f ? ratio : 6.0f;
    }
    return score;
}

static lv_color_t highlight_for(const lv_image_dsc_t *bg)
{
    if (!bg || !bg->data || bg->header.cf != LV_IMG_CF_TRUE_COLOR ||
        bg->header.w != SCR_W || bg->header.h != SCR_H || bg->data_size < SCR_W * SCR_H * 2) {
        return lv_color_hex(MUSIC_MINT);
    }
    enum { COLUMNS = 17, ROWS = 5 };
    float samples[COLUMNS * ROWS];
    int count = 0, red = 0, green = 0, blue = 0;
    const uint16_t *pixels = (const uint16_t *)bg->data;
    for (int row = 0; row < ROWS; ++row) {
        int top = LYRIC_BAND_TOP + LYRIC_BAND_H / 2 + (row - ROWS / 2) * 10;
        for (int col = 0; col < COLUMNS; ++col) {
            int left = (col + 1) * SCR_W / (COLUMNS + 1);
            lv_color_t pixel = { .full = pixels[top * SCR_W + left] };
            lv_color32_t rgb = { .full = lv_color_to32(pixel) };
            red += rgb.ch.red;
            green += rgb.ch.green;
            blue += rgb.ch.blue;
            samples[count++] = luminance(rgb);
        }
    }
    lv_color_hsv_t tone = lv_color_rgb_to_hsv(red / count, green / count, blue / count);
    if (tone.s < 12 || tone.v < 8) tone = lv_color_to_hsv(lv_color_hex(MUSIC_MINT));
    float white = contrast_score(lv_color_white(), samples, count);
    float black = contrast_score(lv_color_black(), samples, count);
    bool light = white >= black;
    lv_color_t limit = light ? lv_color_white() : lv_color_black();
    lv_color_t tint = light ? lv_color_hsv_to_rgb(tone.h, 34, 100) : lv_color_hsv_to_rgb(tone.h, 74, 26);
    float target = (light ? white : black) * 0.98f;
    for (int weight = 255; weight > 0; weight -= 32) {
        lv_color_t ink = lv_color_mix(tint, limit, weight);
        if (contrast_score(ink, samples, count) >= target) return ink;
    }
    return limit;
}

static void update_highlight(const lv_image_dsc_t *bg)
{
    s_highlight_gen = cover_art_get_cover_gen();
    s_highlight = highlight_for(bg);
    if (s_cur_slot >= 0 && s_cur_slot < LYRICS_UI_WINDOW && s_lines[s_cur_slot]) {
        lv_obj_set_style_text_color(s_lines[s_cur_slot], s_highlight, 0);
    }
}

static const lv_font_t *lyric_font_create(void)
{
    s_font = font_ttf_get();
    if (!s_font) s_font = &lv_font_montserrat_26;
    return s_font;
}

/** 把第 idx 行滚到可视区正中
 *
 * 用"两边的绝对坐标之差"算要补滚多少，而不是拿 lv_obj_get_y() 当内容坐标：
 * lv_obj_get_y() 返回的是已经减掉当前滚动量的位置，直接喂给 scroll_to_y 会带着
 * 上一次的偏移量跑飞（越滚越偏）。scroll_by 的增量跟当前滚动无关，一行滚一次也不会累计误差。 */
static void column_y_anim_cb(void *var, int32_t value)
{
    lv_obj_set_style_translate_y((lv_obj_t *)var, value, 0);
}

/** 把整列上下移到"第 idx 行落在窗口正中"
 *
 * 这里**不用 LVGL 的滚动**（lv_obj_scroll_by / scroll_to_y），而是自己搬 s_col 的 y：
 *   - 滚动容器要维护 content 高度、滚动上限、滚动动画、弹性、吸附……任何一环跟 flex 布局
 *     打架，都会出现"歌词闪一下就没了"这种整列跑飞的问题；
 *   - 我们的需求只是"第 N 行居中"，直接算目标 y、夹到合法区间、动画过去，行为完全可控。
 */
static void move_column(int32_t target_y, bool animate)
{
    if (s_col == NULL) {
        return;
    }
    /* 不做上下夹取：窗口只有 5 行、且窗口随播放进度移动，当前行永远能居中；
       夹取反而会让首尾几行对不准中心（整列被顶回顶部）。超出部分由 s_band 裁掉。 */

    /* 上一次的滑动还在跑就先掐掉，否则两个动画同时改 y 会打架（目标 y 差一两像素就抖）。 */
    lv_anim_delete(s_col, column_y_anim_cb);

    if (!animate) {
        lv_obj_set_style_translate_y(s_col, target_y, 0);
        return;
    }

    /* 逐行滑动（参考 night-player 的 ESP32S3 V8 工程：那里给歌词滚动保留动画，
     * 注释里写着"曾经删过一次，是错的"）。我们这边能负担得起的原因：
     *   - 只动 s_col 的 y，重画范围被 s_band 裁在 460×270 内（实测整块 44ms）；
     *   - 距离固定一行（约 96px），时长定死 180ms，不做长度自适应，避免长跳变慢动作。 */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_col);
    lv_anim_set_exec_cb(&a, column_y_anim_cb);
    lv_anim_set_values(&a, lv_obj_get_style_translate_y(s_col, 0), target_y);
    lv_anim_set_duration(&a, LYRIC_SLIDE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

/** 让窗口里的第 slot 行落在可视区正中 */
static void center_slot(int slot, bool animate)
{
    if (slot < 0 || slot >= LYRICS_UI_WINDOW || s_lines[slot] == NULL || s_col == NULL) {
        return;
    }
    lv_obj_update_layout(s_col);
    const int32_t line_center = lv_obj_get_y(s_lines[slot]) + lv_obj_get_height(s_lines[slot]) / 2;
    move_column(LYRIC_BAND_H / 2 - line_center, animate);
}

/** 换窗口：把当前行附近的 7 行文字填进固定位置的 7 个 label
 *
 * 之所以只留一个窗口，而不是把 33 行都建出来：
 * 26px 汉字每个字形都要 FreeType 现场光栅化（实测 ~10ms/字），33 行 ~500 字要
 * 4.2 秒才能建完，界面整个冻住。窗口 7 行 ~110 字仍要 1 秒左右，
 * 所以再拆一层：**每次只填一行**（居中那行先出，其余由 200ms 的 tick 逐行补），
 * 打开歌词页时立刻有内容，剩下的字在接下来的几拍里补齐，界面全程可响应。
 */
static void window_fill(int idx)
{
    int start = idx - LYRICS_UI_HALF;
    if (start > s_line_cnt - LYRICS_UI_WINDOW) {
        start = s_line_cnt - LYRICS_UI_WINDOW;
    }
    if (start < 0) {
        start = 0;
    }
    if (start == s_win_start) {
        return; /* 窗口没变，只改高亮即可 */
    }
    s_win_start = start;
    s_fill_step = 0;
    /* 填充顺序：当前行 → 下一行 → 上一行 → 再外一层……（当前行永远第一个出字） */
    const int slot = idx - start;
    int n = 0;
    s_fill_order[n++] = slot;
    for (int d = 1; n < LYRICS_UI_WINDOW && d < LYRICS_UI_WINDOW; d++) {
        if (slot + d < LYRICS_UI_WINDOW) {
            s_fill_order[n++] = slot + d;
        }
        if (n < LYRICS_UI_WINDOW && slot - d >= 0) {
            s_fill_order[n++] = slot - d;
        }
    }
    while (n < LYRICS_UI_WINDOW) { /* 兜底：不该发生 */
        s_fill_order[n++] = slot;
    }
    for (int i = 0; i < LYRICS_UI_WINDOW; i++) {
        const int line = start + i;
        lv_label_set_text(s_lines[i], (line >= 0 && line < s_line_cnt) ? lyrics_line_text(line) : " ");
        /* 新进窗口的行统一先压暗，apply_current 再把当前行点亮 */
        lv_obj_set_style_text_color(s_lines[i], lv_color_hex(COLOR_LYRIC_DIM), 0);
        lv_obj_set_style_text_opa(s_lines[i], LYRIC_DIM_OPA, 0);
    }
    /* 位图字体取字不花时间，直接一次填满 */
    s_fill_step = LYRICS_UI_WINDOW;
    s_cur_slot = -1; /* 整窗刚重排过，高亮槽位重新认 */
}

/** 往窗口里补一行文字（从中间往上下交替），返回是否还有没填完的 */
static bool window_fill_next(void)
{
    if (s_win_start < 0 || s_fill_step >= LYRICS_UI_WINDOW) {
        return false;
    }
    const int i = s_fill_order[s_fill_step++];
    const int line = s_win_start + i;
    lv_label_set_text(s_lines[i], (line >= 0 && line < s_line_cnt) ? lyrics_line_text(line) : "");
    return s_fill_step < LYRICS_UI_WINDOW;
}

/** 切到第 idx 行：必要时换窗口，再把当前行点亮、居中 */
static void apply_current(int idx, bool animate)
{
    if (idx == s_cur_idx) {
        return;
    }
    s_cur_idx = idx;
    if (idx < 0 || idx >= s_line_cnt) {
        return;
    }


    /* 只重排变化的那一行：
       窗口里的 5 个 label 文字一旦整体平移，LVGL 会把 5 个 label 全部重新排版
       （实测约 250ms）；而换行时真正变贵的是"新进窗口那一行"的字形。
       所以只在当前行贴到窗口边缘时才重排窗口，中间几行只挪高亮（十几 ms）。 */
    const int probe = idx - s_win_start;
    if (s_win_start < 0 || probe < LYRICS_UI_FILL_EDGE || probe > LYRICS_UI_WINDOW - 1 - LYRICS_UI_FILL_EDGE) {
        window_fill(idx);
    }

    const int slot = idx - s_win_start;
    if (s_cur_slot >= 0 && s_cur_slot != slot && s_cur_slot < LYRICS_UI_WINDOW) {
        lv_obj_set_style_text_color(s_lines[s_cur_slot], lv_color_hex(COLOR_LYRIC_DIM), 0);
        lv_obj_set_style_text_opa(s_lines[s_cur_slot], LYRIC_DIM_OPA, 0);
    }
    if (slot >= 0 && slot < LYRICS_UI_WINDOW) {
        lv_obj_set_style_text_color(s_lines[slot], s_highlight, 0);
        lv_obj_set_style_text_opa(s_lines[slot], LV_OPA_COVER, 0);
        s_cur_slot = slot;
    }
    center_slot(slot, animate);
    s_cur_idx = idx;

    if (!animate && slot >= 0 && slot < LYRICS_UI_WINDOW) {
        ESP_LOGI(TAG, "列 y=%d，当前行 y=%d（窗口高 %d，行高 %d，槽位 %d）", (int)lv_obj_get_style_translate_y(s_col, 0),
                 (int)lv_obj_get_y(s_lines[slot]), LYRIC_BAND_H, (int)lv_obj_get_height(s_lines[slot]), slot);
    }
}

/** 当前应该高亮的行号
 *
 * 位置是"已经写进 I2S 的帧数"，而 DMA 队列里还压着 8×511 帧 ≈85ms 的声音没响出来，
 * 再加上 TICK_MS 的采样延迟，直接用 pos 取下标会稳定慢半拍（用户反馈"歌词比音乐慢一点"）。
 * 这里提前 LYRIC_LEAD_MS 去取，让换行落在耳朵听到的那一刻。
 */
static int current_index(void)
{
    return lyrics_index_at(music_player_position_ms() + LYRIC_LEAD_MS);
}

/**
 * 顶栏要显示的曲名：元数据标题 → LRC 的 [ti:] → 文件名（去扩展名）
 *
 * 元数据要等解码器打开文件才读得到，所以这个值在起播后几百毫秒内会变化；
 * tick_cb 每 100ms 比一次，变了就换文字（标签用跑马灯，太长的自动滚）。
 */
static void current_title(char *buf, size_t len)
{
    const char *meta = music_player_meta_title();
    if (meta != NULL && meta[0] != '\0') {
        snprintf(buf, len, "%s", meta);
        return;
    }
    /* 在线曲目：meta 为空，用接口给的歌名 */
    const char *lrc = lyrics_title();
    if (lrc != NULL && lrc[0] != '\0') {
        snprintf(buf, len, "%s", lrc);
        return;
    }
    const char *name = music_player_track_name(music_player_current());
    if (name != NULL && name[0] != '\0') {
        snprintf(buf, len, "%s", name);
        char *dot = strrchr(buf, '.');
        if (dot != NULL) {
            *dot = '\0';
        }
        return;
    }
    buf[0] = '\0';
}

/** 顶栏曲名跟着元数据/切歌更新（只在 tick 里调，持锁） */
static void refresh_title(void)
{
    if (s_title == NULL) {
        return;
    }
    char now[96];
    current_title(now, sizeof(now));
    if (strcmp(now, s_title_shown) == 0) {
        return;
    }
    snprintf(s_title_shown, sizeof(s_title_shown), "%s", now);
    lv_label_set_text(s_title, now);
}

static void build_lyric_list(const lv_font_t *font, lv_obj_t *parent);

static void show_lines(void)
{
    build_lyric_list(lyric_font_create(), s_page);
    int index = lyrics_is_timed() ? current_index() : 0;
    apply_current(index < 0 ? 0 : index, false);
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    if (s_page == NULL) {
        return;
    }
    refresh_title();
    if (s_no_lyric && lyrics_available()) {
        lv_obj_delete(s_no_lyric);
        s_no_lyric = NULL;
        show_lines();
        lv_obj_move_foreground(s_title);
    }
    /* 背景：按当前样式挑图。样式在设置页里改了、模糊图刚算好、换封面，都会在这里换一次 */
    if (s_bg_img != NULL) {
        const lv_image_dsc_t *want = current_bg_src();
        if (want && (lv_image_get_src(s_bg_img) != want || s_highlight_gen != cover_art_get_cover_gen())) {
            lv_image_set_src(s_bg_img, want);
            lv_obj_set_hidden(s_bg_img, false);
            update_highlight(want);
        }
    }
    /* 窗口里还有没填的字：一拍补一行（每行 ~100ms 的字形渲染，摊到几拍做完，界面不冻） */
    if (s_col && s_fill_step < LYRICS_UI_WINDOW) {
        window_fill_next();
    }
    if (lyrics_available() && lyrics_is_timed()) {
        apply_current(current_index(), true);
    }
    if (s_prog_fg != NULL) {
        uint8_t pct = music_player_progress_percent();
        int32_t w = (SCR_W * pct) / 100;
        lv_obj_set_width(s_prog_fg, w);
    }
}

/** 歌词页的返回手势：左滑/右滑都回控制页
 *  判定交给 lvgl_port 的共享手势轮询，见 list_ui.c 的说明 */
static void lyrics_swipe_cb(lv_dir_t dir)
{
    /* 歌词页是左滑进来的，所以"右滑"才是回退；顺手也认下滑，跟别的页面一致 */
    if (dir == LV_DIR_RIGHT || dir == LV_DIR_BOTTOM) {
        lyrics_ui_hide();
    }
}
/** 页面上的点击（空白处）不做任何事，但要吃掉，别让它冒到播放页去切换控制层 */
static void page_clicked_cb(lv_event_t *e)
{
    (void)e;
}

/**
 * 当前应该拿哪张图当背景（按"设置 → 界面 → 歌词背景"的样式走）
 *
 *   BLUR  ：CPU1 上跑的盒式模糊；还没算好就先显示原封面，算好后 tick 会换过去
 *   SCRIM ：封面压暗 50% 烘焙成位图（`build_bg_bitmap()`）
 *   BLACK ：不绘制封面
 *
 * 封面 460x460、对象也是 460x460，1:1 直贴，既快也没有缩放路径的色彩问题。
 */
static const lv_image_dsc_t *current_bg_src(void)
{
    switch (lyrics_style_get()) {
    case LYRICS_STYLE_BLUR: {
        const lv_image_dsc_t *blur = lyrics_bg_get(); /* 顺手把转码任务踢起来 */
        return (blur != NULL) ? blur : cover_art_get_cover_dsc();
    }
    case LYRICS_STYLE_SCRIM:
        return build_bg_bitmap();
    case LYRICS_STYLE_BLACK:
    default:
        return NULL;
    }
}

/**
 * 把当前封面烘一张"压暗 50%"的位图（只在该曲目第一次进歌词页/换歌后做一次）
 *
 * 为什么烘成位图：原来是"封面图 + 一个 50% 不透明度的黑色遮罩对象"两个对象叠着画，
 * 每帧重绘都要做 211K 像素的 alpha 混合；烘进位图之后背景是一张**不透明**的普通图，
 * 每帧只是 1:1 拷贝，省掉整屏混合，滚动歌词时的帧时间明显下降。
 *
 * RGB565 各通道独立减半的技巧：先清掉每个通道的最低位（0xF7DE），再整体右移一位，
 * 等价于 R/G/B 各乘 0.5，且不需要 unpack/pack。
 */
static const lv_image_dsc_t *build_bg_bitmap(void)
{
    const lv_image_dsc_t *cover = cover_art_get_cover_dsc(); /* 注意：不能走 current_bg_src()，会自己调自己 */
    if (cover == NULL || cover->data == NULL) {
        return NULL; /* 还没有封面：页面用纯色底 */
    }
    if (s_bg_built_gen == cover_art_get_cover_gen() && s_bg_dsc.data != NULL) {
        return &s_bg_dsc; /* 同一张封面已经烘过了 */
    }
    if (s_bg_canvas == NULL) {
        s_bg_canvas = (uint8_t *)heap_caps_malloc((size_t)SCR_W * SCR_H * 2,
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_bg_canvas == NULL) {
            ESP_LOGW(TAG, "背景位图分配失败，退回原封面 + 遮罩");
            return cover;
        }
    }

    const int64_t t0 = esp_timer_get_time();
    const uint16_t *src = (const uint16_t *)cover->data;
    uint16_t *dst = (uint16_t *)s_bg_canvas;
    const size_t n = (size_t)SCR_W * SCR_H;
    for (size_t i = 0; i < n; i++) {
        dst[i] = (uint16_t)((src[i] & 0xF7DEu) >> 1);
    }

    memset(&s_bg_dsc, 0, sizeof(s_bg_dsc));
    s_bg_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
    s_bg_dsc.header.w = SCR_W;
    s_bg_dsc.header.h = SCR_H;
    s_bg_dsc.data_size = (uint32_t)((size_t)SCR_W * SCR_H * 2);
    s_bg_dsc.data = s_bg_canvas;
    s_bg_built_gen = cover_art_get_cover_gen();

    ESP_LOGI(TAG, "歌词背景位图已烘焙（%d ms，压暗 50%%）",
             (int)((esp_timer_get_time() - t0) / 1000));
    return &s_bg_dsc;
}

static void build_lyric_list(const lv_font_t *font, lv_obj_t *parent)
{
    /* 窗口：只负责裁剪，不滚动、不吃手势（手势交给页面做返回） */
    s_band = lv_obj_create(parent);
    lv_obj_remove_style_all(s_band);
    lv_obj_set_size(s_band, SCR_W, LYRIC_BAND_H);
    /* 顶到屏幕最下沿，上沿留 LYRIC_BAND_TOP：歌词铺满整屏，但不会压到顶部文件名 */
    lv_obj_set_pos(s_band, 0, LYRIC_BAND_TOP);
    lv_obj_set_scrollable(s_band, false);
    lv_obj_set_clickable(s_band, false);

    /* 整列：高度由内容撑开，竖向 flex 排列；"滚动"是移动它的 y（见 move_column） */
    s_col = lv_obj_create(s_band);
    lv_obj_remove_style_all(s_col);
    lv_obj_set_width(s_col, SCR_W);
    lv_obj_set_height(s_col, LV_SIZE_CONTENT);
    lv_obj_set_pos(s_col, 0, 0);
    lv_obj_set_scrollable(s_col, false);
    lv_obj_set_clickable(s_col, false);
    /* 关键：竖向 flex 排列。漏了它所有 label 会叠在 (0,0) —— 既是"文字重叠"，
       又让每帧都要把几十段文字叠着画一遍，所以又花又卡。 */
    lv_obj_set_flex_flow(s_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(s_col, 8, 0);
    lv_obj_set_style_pad_row(s_col, LINE_GAP, 0);

    s_line_cnt = lyrics_count();
    const int64_t t_create = esp_timer_get_time();
    for (int i = 0; i < LYRICS_UI_WINDOW; i++) {
        lv_obj_t *l = lv_label_create(s_col);
        /* 先放一个空格占位：标签高度按行高撑开，后面换文字时不会整列跳动 */
        lv_label_set_text(l, " ");
        lv_obj_set_width(l, LV_PCT(100));
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(l, font, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(COLOR_LYRIC_DIM), 0);
        lv_obj_set_style_text_opa(l, LYRIC_DIM_OPA, 0);
        lv_obj_set_clickable(l, false);
        s_lines[i] = l;
    }
    s_cur_idx = -1;
    s_win_start = -100000; /* 强制第一帧填满窗口 */
    /* 建完先把布局跑一遍：否则紧随其后的 apply_current() 拿到的是旧坐标（全 0），
       偏移量算错会把整列推到窗口外 —— 表现就是"歌词页一片空白"。 */
    lv_obj_update_layout(s_col);
    ESP_LOGI(TAG, "建 %d 个 label 用时 %d ms，列高 %d", LYRICS_UI_WINDOW,
             (int)((esp_timer_get_time() - t_create) / 1000), (int)lv_obj_get_height(s_col));
}

/** 临时基准：强制整块/单行重绘，测出一次刷新到底花多久 */
void lyrics_ui_bench(void)
{
    if (s_page == NULL) {
        return;
    }
    int64_t t0 = esp_timer_get_time();
    lv_obj_invalidate(s_band);
    lv_refr_now(NULL);
    ESP_LOGI(TAG, "基准：整块重绘 %d ms", (int)((esp_timer_get_time() - t0) / 1000));

    t0 = esp_timer_get_time();
    lv_obj_invalidate(s_band);
    lv_refr_now(NULL);
    ESP_LOGI(TAG, "基准：整块重绘（第二次，字形已缓存）%d ms", (int)((esp_timer_get_time() - t0) / 1000));

    if (s_lines[LYRICS_UI_HALF] != NULL) {
        t0 = esp_timer_get_time();
        lv_obj_invalidate(s_lines[LYRICS_UI_HALF]);
        lv_refr_now(NULL);
        ESP_LOGI(TAG, "基准：单行重绘 %d ms", (int)((esp_timer_get_time() - t0) / 1000));
    }
}
void lyrics_ui_show(const void *cover_src)
{
    if (s_page != NULL) {
        return; /* 已经打开 */
    }
    lv_obj_t *parent = lv_screen_active();
    if (parent == NULL) {
        return;
    }
    (void)parent;

    lvgl_port_set_swipe_cb(lyrics_swipe_cb);

    /* 用**独立屏幕**而不是叠在播放页上的子对象：
     * 叠放时播放页的进度条/时间每秒都在标脏，而它上面盖着不透明的歌词页，
     * LVGL 必须把被盖住的那块重新画一遍 —— 实测就是这么来的"稳态每帧 50ms"。
     * 换成独立屏幕后播放页整个不在渲染树里，只有歌词页自己会被画。 */
    s_page = lv_obj_create(NULL);
    if (s_page == NULL) {
        return;
    }
    lv_screen_load(s_page);
    lv_obj_remove_style_all(s_page);
    lv_obj_set_size(s_page, SCR_W, SCR_H);
    lv_obj_set_style_bg_color(s_page, lv_color_hex(COLOR_PAGE_BG), 0);
    lv_obj_set_style_bg_opa(s_page, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_page, false);
    lv_obj_set_clickable(s_page, true); /* 吃掉空白点击，避免穿透到播放页 */
    lv_obj_add_event_cb(s_page, page_clicked_cb, LV_EVENT_CLICKED, NULL);

    const lv_image_dsc_t *bg = current_bg_src();
    if (lyrics_style_get() != LYRICS_STYLE_BLACK && bg == NULL && cover_src != NULL) {
        bg = (const lv_image_dsc_t *)cover_src;
    }
    update_highlight(bg);
    if (lyrics_style_get() != LYRICS_STYLE_BLACK) {
        s_bg_img = lv_image_create(s_page);
        lv_obj_remove_style_all(s_bg_img);
        if (bg) lv_image_set_src(s_bg_img, bg);
        else lv_obj_set_hidden(s_bg_img, true);
        lv_obj_set_size(s_bg_img, SCR_W, SCR_H);
        lv_obj_center(s_bg_img);
        /* 尺寸和图像都是 460x460，1:1 直贴。
           **不要**用 LV_IMAGE_ALIGN_STRETCH：那会走"带变换的图像绘制"路径，慢且易串色。 */
        lv_image_set_inner_align(s_bg_img, LV_IMAGE_ALIGN_CENTER);
        lv_obj_set_clickable(s_bg_img, false);
    }

    /* ---- 歌词（没有 .lrc 时给一条说明） ---- */
    if (lyrics_available()) {
        const int64_t t_build = esp_timer_get_time();
        show_lines();
        ESP_LOGI(TAG, "歌词列表构建 %d ms（%d 行，%s）", (int)((esp_timer_get_time() - t_build) / 1000), s_line_cnt,
                 lyrics_is_timed() ? "带时间轴" : "无时间轴");
    } else {
        const lv_font_t *font = lyric_font_create();
        s_no_lyric = lv_label_create(s_page);
        lv_obj_set_style_text_font(s_no_lyric, font, 0);
        lv_obj_set_style_text_color(s_no_lyric, lv_color_hex(COLOR_LYRIC_DIM), 0);
        lv_obj_set_style_text_align(s_no_lyric, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(s_no_lyric, SCR_W - 60);
        lv_label_set_long_mode(s_no_lyric, LV_LABEL_LONG_MODE_WRAP);
        lv_label_set_text(s_no_lyric, "暂无歌词");
        lv_obj_center(s_no_lyric);
    }

    /* ---- 顶部：曲名（不再放返回箭头，右滑返回即可） ----
     * 必须建在歌词列表**之后**：歌词窗口铺满整屏（LYRIC_BAND_H = SCR_H），
     * 先建它就会被歌词盖住。放在后面 = 画在歌词上层，顶栏始终可见。
     * 文字取元数据歌名（没有才退回 [ti:]/文件名），宽度不够时跑马灯滚动。 */
    const lv_font_t *tf = font_ttf_get();
    if (tf == NULL) {
        tf = &lv_font_montserrat_24;
    }
    s_title = lv_label_create(s_page);
    lv_obj_set_style_text_font(s_title, tf, 0);
    lv_obj_set_style_text_color(s_title, lv_color_hex(COLOR_TITLE), 0);
    lv_obj_set_style_text_opa(s_title, LV_OPA_80, 0);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    /* 高度按字体行高钉死：比行高矮的话 SCROLL_CIRCULAR 会退化成上下滚 */
    lv_obj_set_height(s_title, lv_font_get_line_height(tf));
    lv_obj_set_width(s_title, SCR_W - 40);
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 14);
    lv_obj_set_style_text_align(s_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_anim_duration(s_title, 12000, 0);
    s_title_shown[0] = '\0';
    refresh_title();

    /* ---- 底部：一条 2px 的播放进度 ---- */
    lv_obj_t *prog_bg = lv_obj_create(s_page);
    lv_obj_remove_style_all(prog_bg);
    lv_obj_set_size(prog_bg, SCR_W, 2);
    lv_obj_align(prog_bg, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(prog_bg, lv_color_hex(COLOR_PROG_BG), 0);
    lv_obj_set_style_bg_opa(prog_bg, LV_OPA_COVER, 0);
    lv_obj_set_clickable(prog_bg, false);

    s_prog_fg = lv_obj_create(s_page);
    lv_obj_remove_style_all(s_prog_fg);
    lv_obj_set_size(s_prog_fg, (SCR_W * music_player_progress_percent()) / 100, 2);
    lv_obj_align(s_prog_fg, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_bg_color(s_prog_fg, lv_color_hex(COLOR_PROG_FG), 0);
    lv_obj_set_style_bg_opa(s_prog_fg, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_prog_fg, false);

    s_tick = lv_timer_create(tick_cb, TICK_MS, NULL);

    /* 不再做整页淡入：把整页 opa 从 0 拉到 255 会让 LVGL 每帧都把 460x460 合成一个临时层
       （423KB 的层分配 + 全屏混合 + QSPI 传输），首帧反而更卡。直接出现更快也更稳。 */

    ESP_LOGI(TAG, "歌词页已打开（%s）", lyrics_available() ? "有歌词" : "无歌词");
}

void lyrics_ui_hide(void)
{
    if (s_page == NULL) {
        return;
    }
    if (s_tick != NULL) {
        lv_timer_delete(s_tick);
        s_tick = NULL;
    }
    /* 滑动动画的 var 就是 s_col，删页面之前必须先掐掉，否则动画下一帧会去碰已释放的对象 */
    if (s_col != NULL) {
        lv_anim_delete(s_col, column_y_anim_cb);
    }
    /* 歌词页现在是独立屏幕：先把播放页切回来（player_ui_resume 里 lv_screen_load），
     * 再删自己的屏幕，否则删掉的是"当前活动屏幕"，显示层会短暂没有内容。
     * 原来这里只 set_swipe_cb(NULL)，于是看过一次歌词后整页就再也划不动了。 */
    player_ui_resume();
    lv_obj_delete(s_page);
    s_page = NULL;
    s_band = NULL;
    s_col = NULL;
    s_bg_img = NULL;
    s_prog_fg = NULL;
    s_no_lyric = NULL;
    s_title = NULL;
    s_title_shown[0] = '\0';
    s_line_cnt = 0;
    s_cur_slot = -1;
    s_cur_idx = -1;
    memset(s_lines, 0, sizeof(s_lines));
    /* 26px 字体故意不释放：缓存着下次开页直接用（FreeType 建 face 要几十毫秒） */
    ESP_LOGI(TAG, "歌词页已关闭");
}

bool lyrics_ui_is_visible(void)
{
    return s_page != NULL;
}

void lyrics_ui_set_position(int64_t ms)
{
    if (s_page == NULL || !lyrics_available()) {
        return;
    }
    apply_current(lyrics_index_at(ms + LYRIC_LEAD_MS), false);
}
