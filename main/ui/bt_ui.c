#include "ui/music_palette.h"
#include "ui/bt_ui.h"
#include "core/network/bt_music.h"
#include "core/ui/font_ttf.h"
#include "core/ui/lvgl_port.h"
#include "ui/font_menu_30.h"
#include "ui/press_feedback.h"
#include <stdio.h>
#include <string.h>

static lv_obj_t *s_root, *s_list, *s_status, *s_action, *s_codec[2];
static lv_timer_t *s_poll;
static lvgl_port_swipe_cb_t s_return;
static bt_music_view_t s_view;
static unsigned s_revision;
static const lv_font_t *s_font;
static lv_obj_t *s_switch, *s_nearby[BT_MUSIC_DEVICES];
static int s_top, s_drawn;
static unsigned s_rows;

bool bt_ui_visible(void)
{
    return s_root != NULL;
}

static lv_obj_t *text(lv_obj_t *parent, const char *value, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_text(label, value);
    lv_obj_center(label);
    return label;
}

static lv_obj_t *button(lv_obj_t *parent, int left, int top, int width, const char *title,
                        lv_event_cb_t callback, uintptr_t index)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_scrollable(row, false);
    lv_obj_set_size(row, width, 58);
    lv_obj_set_pos(row, left, top);
    lv_obj_set_style_bg_color(row, lv_color_hex(UI_THEME(0x253042, MUSIC_HIGH)), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, UI_THEME(17, 24), 0);
    lv_obj_t *caption = text(row, title, s_font, UI_THEME(0xf5f8ff, MUSIC_WHITE));
    lv_label_set_long_mode(caption, LV_LABEL_LONG_DOT);
    lv_obj_set_width(caption, width - 20);
    lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_CENTER, 0);
    press_feedback_attach(row);
    lv_obj_add_event_cb(row, callback, LV_EVENT_CLICKED, (void *)index);
    return row;
}

static void close_page(void)
{
    if (s_view.state == BT_SCANNING) bt_music_stop();
    if (s_poll) lv_timer_delete(s_poll);
    lv_obj_delete(s_root);
    s_root = NULL;
    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(s_return);
}

static void swipe(lv_dir_t direction)
{
    if (direction == LV_DIR_RIGHT) close_page();
}

static void back(lv_event_t *event)
{
    (void)event;
    if (!lvgl_port_touch_moved()) close_page();
}

static void select_device(lv_event_t *event)
{
    if (lvgl_port_touch_moved()) return;
    unsigned index = (uintptr_t)lv_event_get_user_data(event);
    const bt_music_device_t *device;
    if (index >= BT_MUSIC_DEVICES) {
        index -= BT_MUSIC_DEVICES;
        if (index >= s_view.saved_count) return;
        device = &s_view.saved[index];
    } else {
        if (index >= s_view.count) return;
        device = &s_view.devices[index];
    }
    if (s_view.state == BT_CONNECTED || s_view.state == BT_STREAMING) {
        if (!memcmp(device->address, s_view.peer.address, 6)) bt_music_stop();
        else lv_label_set_text(s_status, "请先断开当前设备");
        return;
    }
    if (!bt_music_connect(device)) lv_label_set_text(s_status, "连接请求失败");
}

static void toggle_auto(lv_event_t *event)
{
    (void)event;
    if (!lvgl_port_touch_moved() && !bt_music_toggle_auto()) lv_label_set_text(s_status, "切换失败");
}

static void section(const char *title)
{
    lv_obj_align(text(s_list, title, s_font, UI_THEME(0x9EADC4, MUSIC_MUTED)), LV_ALIGN_TOP_LEFT, 10, s_top);
    s_top += 36;
}

static const char *device_name(bt_music_device_t *device)
{
    if (!device->name[0]) snprintf(device->name, sizeof(device->name), "BT %02X:%02X:%02X",
                                   device->address[3], device->address[4], device->address[5]);
    return device->name;
}

static lv_obj_t *device_row(bt_music_device_t *device, unsigned index, const char *detail, bool active)
{
    lv_obj_t *row = button(s_list, 0, s_top, 420, device_name(device), select_device, index);
    lv_obj_set_style_bg_color(row, lv_color_hex(active ? UI_THEME(0x12384B, MUSIC_SELECTED) : UI_THEME(0x1B2330, MUSIC_SURFACE)), 0);
    lv_obj_t *name = lv_obj_get_child(row, 0);
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_width(name, active ? 224 : 290);
    lv_obj_align(name, LV_ALIGN_LEFT_MID, 16, 0);
    lv_obj_t *status = text(row, detail, s_font, active ? UI_THEME(0x70DAFF, MUSIC_PRIMARY) : UI_THEME(0x9EADC4, MUSIC_MUTED));
    lv_obj_align(status, LV_ALIGN_RIGHT_MID, -16, 0);
    s_top += 64;
    s_rows++;
    return name;
}

static void update_nearby(void)
{
    for (unsigned index = 0; index < s_view.count; index++) {
        bt_music_device_t *device = &s_view.devices[index];
        unsigned saved = 0;
        while (saved < s_view.saved_count && memcmp(s_view.saved[saved].address, device->address, 6)) saved++;
        if (saved < s_view.saved_count) continue;
        if (!s_nearby[index]) s_nearby[index] = device_row(device, index, "配对", false);
        else if (strcmp(lv_label_get_text(s_nearby[index]), device_name(device)))
            lv_label_set_text(s_nearby[index], device->name);
    }
}

static void action(lv_event_t *event)
{
    (void)event;
    if (lvgl_port_touch_moved()) return;
    bool idle = s_view.state == BT_IDLE || s_view.state == BT_FAILED;
    if (!(idle ? bt_music_scan() : bt_music_stop())) lv_label_set_text(s_status, "蓝牙暂不可用");
}

static void highlight(void)
{
    bool aac = bt_music_prefers_aac();
    for (int index = 0; index < 2; index++) {
        lv_obj_set_style_bg_color(s_codec[index], lv_color_hex(index == aac ? UI_THEME(0x196D98, MUSIC_SELECTED) : UI_THEME(0x253042, MUSIC_HIGH)), 0);
    }
}

static void choose_codec(lv_event_t *event)
{
    if (lvgl_port_touch_moved()) return;
    if (s_view.state == BT_CONNECTING || s_view.state == BT_STOPPING || s_view.state == BT_STARTING) return;
    if (!bt_music_prefer((uintptr_t)lv_event_get_user_data(event) != 0)) lv_label_set_text(s_status, "切换失败");
    highlight();
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    bt_music_snapshot(&s_view);
    if (s_revision == s_view.revision) return;
    s_revision = s_view.revision;
    static const char *const captions[] = {"扫描", "取消", "停止", "取消", "断开", "断开", "断开中", "重扫", "取消"};
    static const char *const messages[] = {"点击扫描发现附近设备", "正在启动蓝牙", "正在搜索附近设备…",
        "正在连接…", "正在协商音频…", "已连接", "正在断开…", "连接失败，点击设备重试", "等待自动回连…"};
    lv_label_set_text(s_action, captions[s_view.state]);
    const char *message = messages[s_view.state];
    if (s_view.save_error) message = "保存失败，请检查存储空间";
    else if (s_view.state == BT_CONNECTED && s_view.audio_error) message = "音频已暂停，请断开后重连";
    else if (s_view.state == BT_FAILED && s_view.audio_error) message = "蓝牙音频传输失败，请重新连接";
    else if (s_view.state == BT_CONNECTING && s_view.automatic) message = "正在自动回连…";
    else if (s_view.state == BT_IDLE && s_view.saved_count) message = "点击已保存的设备连接";
    else if (s_view.state == BT_IDLE && s_view.count) message = "点击附近设备配对";
    else if (s_view.state == BT_STREAMING && s_view.fallback) message = "已回退至 SBC";
    lv_label_set_text(s_status, message);
    lv_obj_set_style_bg_color(s_switch, lv_color_hex(s_view.auto_connect ? UI_THEME(0x36BF83, MUSIC_SELECTED) : UI_THEME(0x465064, MUSIC_LINE)), 0);
    lv_obj_align(lv_obj_get_child(s_switch, 0), s_view.auto_connect ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID,
                 s_view.auto_connect ? -4 : 4, 0);
    if (s_view.state == BT_SCANNING && s_drawn == BT_SCANNING && s_view.count) {
        update_nearby();
        return;
    }
    s_drawn = s_view.state;
    lv_obj_clean(s_list);
    s_top = 0;
    s_rows = 0;
    memset(s_nearby, 0, sizeof(s_nearby));
    if (s_view.saved_count) {
        section("我的设备");
        for (unsigned index = 0; index < s_view.saved_count; index++) {
            bt_music_device_t *device = &s_view.saved[index];
            bool match = !memcmp(device->address, s_view.peer.address, 6);
            const char *detail = "未连接";
            if (match && s_view.state == BT_STREAMING) detail = s_view.aac ? "已连接 · AAC" : "已连接 · SBC";
            else if (match && s_view.state == BT_CONNECTED) detail = "已连接";
            else if (match && s_view.state == BT_CONNECTING) detail = "连接中";
            else if (match && s_view.state == BT_RETRYING) detail = "等待回连";
            else match = false;
            device_row(device, BT_MUSIC_DEVICES + index, detail, match);
        }
    }
    if (s_view.state == BT_SCANNING || s_view.state == BT_IDLE || s_view.state == BT_FAILED) {
        section("其他设备");
        s_rows = 0;
        update_nearby();
        if (!s_rows && s_view.state != BT_SCANNING) {
            lv_obj_t *empty = text(s_list, "请将耳机置于配对模式", s_font, UI_THEME(0x8998AE, MUSIC_DIM));
            lv_obj_align(empty, LV_ALIGN_TOP_LEFT, 12, s_top + 8);
        }
    }
    lv_obj_scroll_to_y(s_list, 0, LV_ANIM_OFF);
}

void bt_ui_open(lv_event_t *event)
{
    (void)event;
    if (s_root || lvgl_port_touch_moved()) return;
    s_return = lvgl_port_get_swipe_cb();
    lvgl_port_reset_gesture();
    lvgl_port_set_swipe_cb(swipe);
    s_font = font_ttf_get();
    if (!s_font) s_font = &font_menu_30;
    s_root = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(s_root);
    lv_obj_set_size(s_root, 460, 460);
    lv_obj_set_scrollable(s_root, false);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_root, lv_color_hex(MUSIC_BG), 0);
    lv_obj_t *arrow = text(s_root, LV_SYMBOL_LEFT, &lv_font_montserrat_24, UI_THEME(0xffffff, MUSIC_WHITE));
    lv_obj_align(arrow, LV_ALIGN_TOP_LEFT, 32, 26);
    lv_obj_set_clickable(arrow, true);
    lv_obj_set_ext_click_area(arrow, 18);
    lv_obj_add_event_cb(arrow, back, LV_EVENT_CLICKED, NULL);
    lv_obj_align(text(s_root, "蓝牙", s_font, UI_THEME(0xffffff, MUSIC_WHITE)), LV_ALIGN_TOP_MID, 0, 21);
    s_action = lv_obj_get_child(button(s_root, 322, 10, 118, "扫描", action, 0), 0);
    s_codec[0] = button(s_root, 20, 75, 125, "SBC 优先", choose_codec, 0);
    s_codec[1] = button(s_root, 151, 75, 125, "AAC 优先", choose_codec, 1);
    lv_obj_align(text(s_root, "自动回连", s_font, UI_THEME(0xe2eaff, MUSIC_WHITE)), LV_ALIGN_TOP_LEFT, 284, 89);
    s_switch = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_switch);
    lv_obj_set_scrollable(s_switch, false);
    lv_obj_set_size(s_switch, 56, 34);
    lv_obj_set_pos(s_switch, 388, 87);
    lv_obj_set_style_radius(s_switch, 17, 0);
    lv_obj_set_style_bg_opa(s_switch, LV_OPA_COVER, 0);
    lv_obj_set_ext_click_area(s_switch, 8);
    lv_obj_add_event_cb(s_switch, toggle_auto, LV_EVENT_CLICKED, NULL);
    lv_obj_t *knob = lv_obj_create(s_switch);
    lv_obj_remove_style_all(knob);
    lv_obj_set_clickable(knob, false);
    lv_obj_set_scrollable(knob, false);
    lv_obj_set_size(knob, 26, 26);
    lv_obj_set_style_radius(knob, 13, 0);
    lv_obj_set_style_bg_color(knob, lv_color_hex(UI_THEME(0xffffff, MUSIC_WHITE)), 0);
    lv_obj_set_style_bg_opa(knob, LV_OPA_COVER, 0);
    highlight();
    s_status = text(s_root, "", s_font, UI_THEME(0xB7C6DB, MUSIC_MUTED));
    lv_obj_set_width(s_status, 420);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 142);
    s_list = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_size(s_list, 420, 268);
    lv_obj_set_pos(s_list, 20, 180);
    s_drawn = -1;
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    s_revision = UINT_MAX;
    refresh(NULL);
    s_poll = lv_timer_create(refresh, 250, NULL);
}
