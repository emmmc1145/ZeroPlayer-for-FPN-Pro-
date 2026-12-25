#include "ui/reader_ui.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_heap_caps.h"
#include "esp_crc.h"
#include "nvs.h"
#include "ff.h"
#include "core/hardware/board_clock.h"
#include "core/hardware/keys.h"
#include "core/ui/font_ttf.h"
#include "core/ui/lvgl_port.h"
#include "ui/font_menu_30.h"
#include "ui/menu_ui.h"
#include "ui/virtual_list.h"
#include "src/misc/lv_txt.h"

#define BOOK_DIR "/sdcard/txt"
#define PAPER (s_night ? 0x000000 : 0xF8E9BC)
#define INK (s_night ? 0xD8D6CE : 0x392D1D)
#define MUTED (s_night ? 0xA3A097 : 0x786344)
#define ROW_COLOR (s_night ? 0x171717 : 0xF1DEAA)
#define PAGE_WIDTH 408
#define PAGE_HEIGHT 378
#define LINE_GAP 7
#define CHUNK 4096
#define BOOKMARK_COUNT 32

typedef struct {
    uint32_t path_crc;
    int32_t size, start, end;
    uint32_t gbk;
} bookmark_t;

typedef struct {
    FILE *file;
    uint32_t path_crc;
    long size, next, anchor_end;
    long *offsets;
    size_t page, capacity;
    bool gbk;
    uint8_t raw[CHUNK];
    char text[CHUNK * 3 + 1];
    uint16_t source[CHUNK * 3 + 1];
} book_t;

static book_t *s_book;
static bool s_night;
static lv_obj_t *s_mode, *s_arrow;
static lv_obj_t *s_screen, *s_list, *s_body, *s_title, *s_info;
static lv_obj_t *s_dialog, *s_slider, *s_percent;
static lv_timer_t *s_timer, *s_scan;
static DIR *s_dir;
static char **s_names;
static size_t s_count;
static const lv_font_t *s_font;

bool reader_ui_blocks_panel(void)
{
    return s_screen && lv_scr_act() == s_screen && (!s_book || s_dialog);
}

static lv_obj_t *label(const char *text, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *obj = lv_label_create(s_screen);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_label_set_text(obj, text);
    return obj;
}

static void update_info(lv_timer_t *timer)
{
    (void)timer;
    if (lv_scr_act() != s_screen) return;
    char clock[8] = "--:--", battery[8] = "--%";
    struct tm date;
    time_t wall;
    if (board_clock_read(&wall) == ESP_OK && gmtime_r(&wall, &date)) {
        strftime(clock, sizeof(clock), "%H:%M", &date);
    }
    int level = keys_battery_percent();
    if (level >= 0 && level <= 100) snprintf(battery, sizeof(battery), "%d%%", level);
    lv_label_set_text_fmt(s_info, "%s  %s " LV_SYMBOL_BATTERY_FULL, clock, battery);
}

static int utf8_length(const uint8_t *data, size_t left)
{
    uint8_t first = data[0];
    if (first < 128) return 1;
    if (first < 0xc2 || first > 0xf4) return -1;
    int bytes = first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
    if (left < bytes) return 0;
    for (int index = 1; index < bytes; index++) {
        if ((data[index] & 0xc0) != 0x80) return -1;
    }
    if ((first == 0xe0 && data[1] < 0xa0) || (first == 0xed && data[1] >= 0xa0) ||
        (first == 0xf0 && data[1] < 0x90) || (first == 0xf4 && data[1] >= 0x90)) return -1;
    return bytes;
}

static size_t decode(book_t *book, size_t count, long start)
{
    size_t input = 0, output = 0;
    bool more = start + count < book->size;
    if (!start && count >= 3 && !memcmp(book->raw, "\xef\xbb\xbf", 3)) input = 3;
    else if (!start) {
        for (size_t pos = 0; pos < count;) {
            int bytes = utf8_length(book->raw + pos, count - pos);
            if (bytes < 0) book->gbk = true;
            if (bytes <= 0) break;
            pos += bytes;
        }
    }
    book->source[0] = input;
    while (input < count) {
        uint8_t value = book->raw[input];
        size_t left = count - input;
        if (value < 128) {
            if (value == '\r' && left == 1 && more) break;
            input++;
            if (value == '\r') {
                if (left > 1 && book->raw[input] == '\n') input++;
                value = '\n';
            }
            book->text[output++] = value < 32 && value != '\n' ? ' ' : value;
        } else if (book->gbk) {
            if (left == 1 && more) break;
            uint16_t code = left > 1 ? ff_oem2uni((value << 8) | book->raw[input + 1], 936) : 0;
            input += code ? 2 : 1;
            if (!code) code = 0xfffd;
            if (code >= 0x800) book->text[output++] = 0xe0 | (code >> 12);
            book->text[output++] = (code >= 0x800 ? 0x80 : 0xc0) | ((code >> 6) & 63);
            book->text[output++] = 0x80 | (code & 63);
        } else {
            int bytes = utf8_length(book->raw + input, left);
            if (!bytes && more) break;
            if (bytes <= 0) {
                book->text[output++] = '?';
                input++;
            } else {
                memcpy(book->text + output, book->raw + input, bytes);
                input += bytes;
                output += bytes;
            }
        }
        book->source[output] = input;
    }
    book->text[output] = 0;
    return output;
}

static bool find_bookmark(nvs_handle_t handle, char key[8], bookmark_t *mark)
{
    for (unsigned slot = 0; slot < BOOKMARK_COUNT; slot++) {
        snprintf(key, 8, "book%u", slot);
        size_t bytes = sizeof(*mark);
        if (nvs_get_blob(handle, key, mark, &bytes) == ESP_OK && bytes == sizeof(*mark) &&
            mark->path_crc == s_book->path_crc) return true;
    }
    return false;
}

bool reader_ui_save_progress(void)
{
    if (!s_book || !s_book->next || !s_book->offsets) return true;
    bookmark_t mark = {
        .path_crc = s_book->path_crc,
        .size = s_book->size,
        .start = s_book->offsets[s_book->page],
        .end = s_book->page ? 0 : s_book->anchor_end,
        .gbk = s_book->gbk,
    };
    nvs_handle_t handle;
    if (nvs_open("reader", NVS_READWRITE, &handle) != ESP_OK) return false;
    char key[8];
    bookmark_t previous;
    bool found = find_bookmark(handle, key, &previous);
    uint8_t slot = 0;
    if (!found) {
        nvs_get_u8(handle, "next", &slot);
        snprintf(key, sizeof(key), "book%u", slot % BOOKMARK_COUNT);
    }
    esp_err_t err = nvs_set_blob(handle, key, &mark, sizeof(mark));
    if (err == ESP_OK && !found) err = nvs_set_u8(handle, "next", (slot + 1) % BOOKMARK_COUNT);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err == ESP_OK;
}

static unsigned progress(void)
{
    return s_book->size ? (uint64_t)s_book->next * 1000 / s_book->size : 0;
}

static void render_page(size_t page, long start, long end)
{
    book_t *book = s_book;
    if (page >= book->capacity) {
        size_t capacity = book->capacity + 128;
        long *offsets = heap_caps_realloc(book->offsets, capacity * sizeof(long), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!offsets) {
            lv_label_set_text(s_title, "内存不足");
            return;
        }
        book->offsets = offsets;
        book->capacity = capacity;
    }
    if (end > 0) start = end > CHUNK / 2 ? end - CHUNK / 2 : 0;
    if (fseek(book->file, start, SEEK_SET)) goto failed;
    clearerr(book->file);
    size_t count = fread(book->raw, 1, CHUNK, book->file);
    if (ferror(book->file) || (!count && start < book->size)) goto failed;
    if (end && start) {
        size_t skip = 0;
        if (book->gbk) {
            while (skip < 512 && skip < count && book->raw[skip] >= 0x40) skip++;
            if (skip == 512 || skip == count) skip = 0;
        } else {
            while (skip < count && (book->raw[skip] & 0xc0) == 0x80) skip++;
        }
        if (skip < count && book->raw[skip] == '\n' && skip && book->raw[skip - 1] == '\r') skip--;
        memmove(book->raw, book->raw + skip, count - skip);
        count -= skip;
        start += skip;
    }
    size_t length = decode(book, count, start);
    size_t used = 0, first = 0;
    int rows = (PAGE_HEIGHT + LINE_GAP) / (lv_font_get_line_height(s_font) + LINE_GAP);
    if (rows < 1 || rows > 48) goto failed;
    uint16_t lines[48];
    int total = 0;
    while (used < length) {
        uint32_t bytes = _lv_txt_get_next_line(book->text + used, s_font, 0, PAGE_WIDTH, NULL, LV_TEXT_FLAG_NONE);
        if (!bytes || bytes > length - used) goto failed;
        if (end && start + book->source[used + bytes] > end) {
            size_t limit = used;
            while (limit < used + bytes && start + book->source[limit] < end) {
                int step = utf8_length((uint8_t *)book->text + limit, length - limit);
                if (step <= 0) goto failed;
                limit += step;
            }
            bytes = limit - used;
            if (!bytes) break;
        }
        lines[total++ % rows] = used;
        used += bytes;
        if (end ? start + book->source[used] >= end : total >= rows) break;
    }
    if (end && total < rows && !start && end < book->size &&
        (!book->next || end != book->offsets[0])) {
        render_page(0, 0, 0);
        return;
    }
    if (total > rows) first = lines[total % rows];
    book->page = page;
    book->offsets[page] = first ? start + book->source[first] : start;
    book->next = start + book->source[used];
    if (!page) book->anchor_end = end ? book->next : 0;
    book->text[used] = 0;
    lv_label_set_text(s_body, used ? book->text + first : "文件为空");
    lv_label_set_text_fmt(s_title, "%u.%u%%", progress() / 10, progress() % 10);
    return;
failed:
    lv_label_set_text(s_title, "读取失败");
}

static void close_book(void)
{
    if (s_book->file) fclose(s_book->file);
    free(s_book->offsets);
    free(s_book);
    s_book = NULL;
    lv_label_set_text(s_body, "");
    lv_obj_set_hidden(s_body, true);
    lv_obj_set_hidden(s_list, false);
    lv_obj_set_style_text_font(s_title, s_font, 0);
    lv_label_set_text(s_title, "小说");
}

static void open_book(uint32_t index, void *user)
{
    (void)user;
    if (lvgl_port_touch_moved() || s_book || index >= s_count) return;
    s_book = heap_caps_calloc(1, sizeof(book_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_book) {
        lv_label_set_text(s_title, "内存不足");
        return;
    }
    s_book->file = fopen(s_names[index], "rb");
    if (!s_book->file || fseek(s_book->file, 0, SEEK_END) || (s_book->size = ftell(s_book->file)) < 0) {
        close_book();
        lv_label_set_text(s_title, "打开失败");
        return;
    }
    lv_obj_set_hidden(s_list, true);
    lv_obj_set_hidden(s_body, false);
    lv_obj_set_style_text_font(s_title, &lv_font_montserrat_20, 0);
    s_book->path_crc = esp_crc32_le(0, (const uint8_t *)s_names[index], strlen(s_names[index]));
    nvs_handle_t handle;
    if (nvs_open("reader", NVS_READONLY, &handle) == ESP_OK) {
        bookmark_t mark;
        char key[8];
        bool found = find_bookmark(handle, key, &mark);
        nvs_close(handle);
        if (found && mark.size == s_book->size && mark.start >= 0 && mark.start < mark.size &&
            (!mark.end || (mark.end > mark.start && mark.end <= mark.size)) && mark.gbk <= 1) {
            s_book->gbk = mark.gbk;
            render_page(0, mark.start, mark.end);
            return;
        }
    }
    render_page(0, 0, 0);
}

static void turn(bool forward)
{
    if (!s_book || s_dialog || !s_book->offsets || !s_book->next) return;
    if (forward && s_book->next < s_book->size && s_book->next > s_book->offsets[s_book->page]) {
        render_page(s_book->page + 1, s_book->next, 0);
    } else if (!forward && s_book->page) {
        size_t previous = s_book->page - 1;
        render_page(previous, s_book->offsets[previous], previous ? 0 : s_book->anchor_end);
    } else if (!forward && s_book->offsets[0] > 0) {
        render_page(0, 0, s_book->offsets[0]);
    }
}

static void percent_changed(lv_event_t *event)
{
    (void)event;
    unsigned value = lv_slider_get_value(s_slider);
    lv_label_set_text_fmt(s_percent, "%u.%u%%", value / 10, value % 10);
}

static void finish_jump(lv_event_t *event)
{
    if (!s_dialog || lvgl_port_touch_moved()) return;
    unsigned value = lv_slider_get_value(s_slider);
    bool apply = lv_event_get_user_data(event) != NULL;
    lv_obj_delete(s_dialog);
    s_dialog = NULL;
    if (!apply || (value == progress() && value != 0)) return;
    long target = (uint64_t)s_book->size * value / 1000;
    render_page(0, 0, target);
}

static void show_jump(lv_event_t *event)
{
    (void)event;
    if (!s_book || !s_book->size || s_dialog || lvgl_port_touch_moved()) return;
    s_dialog = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_dialog);
    lv_obj_set_size(s_dialog, 460, 460);
    lv_obj_set_scrollable(s_dialog, false);
    lv_obj_set_style_bg_color(s_dialog, lv_color_hex(s_night ? 0x000000 : INK), 0);
    lv_obj_set_style_bg_opa(s_dialog, LV_OPA_40, 0);
    lv_obj_add_event_cb(s_dialog, finish_jump, LV_EVENT_CLICKED, NULL);
    lv_obj_t *card = lv_obj_create(s_dialog);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 396, 264);
    lv_obj_center(card);
    lv_obj_set_scrollable(card, false);
    lv_obj_set_style_bg_color(card, lv_color_hex(s_night ? ROW_COLOR : PAPER), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 24, 0);
    lv_obj_set_style_text_font(card, s_font, 0);
    lv_obj_set_style_text_color(card, lv_color_hex(INK), 0);
    lv_obj_t *heading = lv_label_create(card);
    lv_label_set_text(heading, "阅读进度");
    lv_obj_align(heading, LV_ALIGN_TOP_MID, 0, 18);
    s_percent = lv_label_create(card);
    lv_obj_set_style_text_font(s_percent, &lv_font_montserrat_32, 0);
    lv_obj_align(s_percent, LV_ALIGN_TOP_MID, 0, 62);
    s_slider = lv_slider_create(card);
    lv_obj_set_size(s_slider, 318, 12);
    lv_obj_align(s_slider, LV_ALIGN_CENTER, 0, 5);
    lv_obj_set_ext_click_area(s_slider, 20);
    lv_slider_set_range(s_slider, 0, 1000);
    lv_slider_set_value(s_slider, progress(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_slider, lv_color_hex(s_night ? 0x454545 : 0xDFCA98), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_slider, lv_color_hex(MUTED), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_slider, lv_color_hex(INK), LV_PART_KNOB);
    lv_obj_add_event_cb(s_slider, percent_changed, LV_EVENT_VALUE_CHANGED, NULL);
    percent_changed(NULL);
    for (int apply = 0; apply < 2; apply++) {
        lv_obj_t *button = lv_obj_create(card);
        lv_obj_remove_style_all(button);
        lv_obj_set_scrollable(button, false);
        lv_obj_set_size(button, 162, 56);
        lv_obj_align(button, LV_ALIGN_BOTTOM_MID, apply ? 88 : -88, -20);
        lv_obj_set_style_radius(button, 16, 0);
        lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(button, lv_color_hex(apply ? INK : (s_night ? 0x353535 : 0xECD9A7)), 0);
        lv_obj_set_style_text_color(button, lv_color_hex(apply ? PAPER : INK), 0);
        lv_obj_t *caption = lv_label_create(button);
        lv_label_set_text(caption, apply ? "跳转" : "取消");
        lv_obj_center(caption);
        lv_obj_add_event_cb(button, finish_jump, LV_EVENT_CLICKED, apply ? card : NULL);
    }
}

static void tapped(lv_event_t *event)
{
    (void)event;
    if (lvgl_port_touch_moved() || !s_book) return;
    lv_point_t point;
    lv_indev_get_point(lv_indev_get_act(), &point);
    turn(point.x >= 230);
}

static void back(void)
{
    if (s_book) {
        close_book();
        return;
    }
    if (s_scan) lv_timer_delete(s_scan);
    if (s_dir) closedir(s_dir);
    if (s_timer) lv_timer_delete(s_timer);
    s_scan = NULL;
    s_dir = NULL;
    lvgl_port_set_swipe_cb(NULL);
    lv_obj_delete(s_screen);
    s_screen = NULL;
    s_list = NULL;
    for (size_t index = 0; index < s_count; index++) free(s_names[index]);
    free(s_names);
    s_names = NULL;
    s_count = 0;
    menu_ui_show();
}

static void back_clicked(lv_event_t *event)
{
    (void)event;
    if (!lvgl_port_touch_moved()) back();
}

static void swipe(lv_dir_t dir)
{
    if (!s_book && dir == LV_DIR_RIGHT) back();
    else if (dir == LV_DIR_LEFT || dir == LV_DIR_RIGHT) turn(dir == LV_DIR_LEFT);
}

static void bind_name(virtual_list_cell_t *cell, uint32_t index, const void *item, void *user)
{
    (void)item;
    (void)user;
    lv_obj_set_style_bg_color(lv_obj_get_parent(cell->text), lv_color_hex(ROW_COLOR), 0);
    lv_label_set_text(cell->text, s_names[index] + sizeof(BOOK_DIR));
    lv_obj_set_style_text_color(cell->text, lv_color_hex(INK), 0);
    lv_label_set_text(cell->icon, LV_SYMBOL_FILE);
    lv_obj_set_style_text_color(cell->icon, lv_color_hex(MUTED), 0);
}

static int compare_names(const void *first, const void *second)
{
    return strcasecmp(*(char *const *)first, *(char *const *)second);
}

static void scan(lv_timer_t *timer)
{
    bool full = false;
    for (int batch = 0; batch < 16; batch++) {
        struct dirent *entry = readdir(s_dir);
        if (!entry) break;
        const char *ext = strrchr(entry->d_name, '.');
        if (entry->d_type != DT_DIR && entry->d_name[0] != '.' && ext && !strcasecmp(ext, ".txt")) {
            if (s_count % 64 == 0) {
                char **names = heap_caps_realloc(s_names, (s_count + 64) * sizeof(char *), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (!names) { full = true; break; }
                s_names = names;
            }
            size_t size = sizeof(BOOK_DIR "/") + strlen(entry->d_name);
            char *path = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!path) { full = true; break; }
            snprintf(path, size, BOOK_DIR "/%s", entry->d_name);
            s_names[s_count++] = path;
        }
        if (batch == 15) return;
    }
    closedir(s_dir);
    s_dir = NULL;
    s_scan = NULL;
    lv_timer_delete(timer);
    if (!s_count) {
        lv_label_set_text(s_body, full ? "内存不足" : "请在 TF 卡 /txt 目录放入 .txt 文件");
        return;
    }
    qsort(s_names, s_count, sizeof(char *), compare_names);
    virtual_list_cfg_t config = {
        .font = s_font, .icon_font = &lv_font_montserrat_20, .icon_width = 34,
        .w = 420, .h = 382, .item_height = 65, .row_height = 58, .row_radius = 14,
        .pad_left = 16, .pad_right = 16, .row_bg = ROW_COLOR,
    };
    s_list = virtual_list_create(s_screen, &config, s_count, NULL, 1, bind_name, NULL);
    if (!s_list) {
        lv_label_set_text(s_body, "内存不足");
        return;
    }
    lv_obj_set_hidden(s_body, true);
    if (full) lv_label_set_text(s_title, "部分载入");
    lv_obj_set_pos(s_list, 20, 62);
    virtual_list_set_selected_cb(s_list, open_book);
}

static void toggle_night(lv_event_t *event)
{
    (void)event;
    if (s_dialog || lvgl_port_touch_moved()) return;
    s_night = !s_night;
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(PAPER), 0);
    lv_obj_set_style_text_color(s_arrow, lv_color_hex(INK), 0);
    lv_obj_set_style_text_color(s_title, lv_color_hex(INK), 0);
    lv_obj_set_style_text_color(s_body, lv_color_hex(INK), 0);
    lv_obj_set_style_text_color(s_info, lv_color_hex(MUTED), 0);
    lv_obj_set_style_text_color(s_mode, lv_color_hex(INK), 0);
    lv_label_set_text(s_mode, s_night ? "日间" : "夜间");
    if (s_list) virtual_list_refresh(s_list);
}

void reader_ui_show(void)
{
    s_font = font_ttf_get();
    if (!s_font) s_font = &font_menu_30;
    s_screen = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_screen);
    lv_obj_set_scrollable(s_screen, false);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(PAPER), 0);
    s_arrow = label(LV_SYMBOL_LEFT, &lv_font_montserrat_24, INK);
    lv_obj_set_pos(s_arrow, 32, 16);
    lv_obj_set_clickable(s_arrow, true);
    lv_obj_set_ext_click_area(s_arrow, 16);
    lv_obj_add_event_cb(s_arrow, back_clicked, LV_EVENT_CLICKED, NULL);
    s_mode = label(s_night ? "日间" : "夜间", s_font, INK);
    lv_obj_set_pos(s_mode, 80, 16);
    lv_obj_set_clickable(s_mode, true);
    lv_obj_set_ext_click_area(s_mode, 10);
    lv_obj_add_event_cb(s_mode, toggle_night, LV_EVENT_CLICKED, NULL);
    s_title = label("小说", s_font, INK);
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 16);
    lv_obj_set_clickable(s_title, true);
    lv_obj_set_ext_click_area(s_title, 15);
    lv_obj_add_event_cb(s_title, show_jump, LV_EVENT_CLICKED, NULL);
    s_info = label("", &lv_font_montserrat_16, MUTED);
    lv_obj_align(s_info, LV_ALIGN_TOP_RIGHT, -24, 20);
    s_body = label("正在读取…", s_font, INK);
    lv_obj_set_pos(s_body, 26, 62);
    lv_obj_set_size(s_body, PAGE_WIDTH, PAGE_HEIGHT);
    lv_obj_set_style_text_line_space(s_body, LINE_GAP, 0);
    lv_obj_set_style_text_letter_space(s_body, 0, 0);
    lv_obj_set_clickable(s_body, true);
    lv_obj_add_event_cb(s_body, tapped, LV_EVENT_CLICKED, NULL);
    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(swipe);
    lv_screen_load(s_screen);
    update_info(NULL);
    s_timer = lv_timer_create(update_info, 10000, NULL);
    s_dir = opendir(BOOK_DIR);
    if (s_dir) s_scan = lv_timer_create(scan, 15, NULL);
    if (!s_scan) lv_label_set_text(s_body, "请检查 TF 卡和 /txt 目录");
}
