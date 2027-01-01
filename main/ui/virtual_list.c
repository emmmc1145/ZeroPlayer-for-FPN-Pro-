#include "ui/virtual_list.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "vlist";

/* 未绑定到任何条目的行槽哨兵值 */
#include "ui/music_palette.h"
#define VLIST_NO_INDEX 0xFFFFFFFFu

#define VLIST_MAX_CONTENT_H LV_COORD_MAX

typedef struct {
    lv_obj_t *root;   /* 行容器（卡片底色、定位、点击目标） */
    lv_obj_t *icon;   /* 图标 label */
    lv_obj_t *text;   /* 文本 label */
} vlist_row_t;

typedef struct {
    const void *data;
    uint32_t item_size;
    uint32_t item_count;
    lv_coord_t item_height;
    lv_coord_t row_height;
    lv_coord_t viewport_h;
    lv_coord_t text_w;

    virtual_list_bind_cb_t bind_cb;
    virtual_list_selected_cb_t selected_cb;
    void *user_data;

    lv_obj_t *placeholder;
    vlist_row_t *rows;
    uint32_t *row_indices;
    uint32_t row_count;
    int32_t selected;
    bool marquee;
    /* 多选外观：打开后卡片底色按 sel_flags[index] 变化 */
    bool select_mode;
    const uint8_t *sel_flags;
    virtual_list_long_press_cb_t long_press_cb;
    uint32_t row_bg;
    uint32_t sel_bg;
    /* 上一次绑定时视口覆盖的条目区间：不变就不用重新分配行槽（滚动的大头开销） */
    uint32_t last_first;
    uint32_t last_last;
} vlist_state_t;

static vlist_state_t *vlist_state(lv_obj_t *list)
{
    return (vlist_state_t *)lv_obj_get_user_data(list);
}

/** 把一行绑定到第 index 条数据：内容交给外部回调填 */
static void vlist_bind_row(vlist_state_t *st, vlist_row_t *row, uint32_t index)
{
    const uint8_t *item = (st->data != NULL)
                              ? (const uint8_t *)st->data + (size_t)index * st->item_size
                              : NULL;
    virtual_list_cell_t cell = { .icon = row->icon, .text = row->text };
    st->bind_cb(&cell, index, item, st->user_data);
    /* 多选外观：选中的卡片换成强调底色（不改文字色，跑马灯不受影响） */
    if (st->select_mode && st->sel_flags != NULL && index < st->item_count) {
        const bool on = (st->sel_flags[index] != 0);
        lv_obj_set_style_bg_color(row->root,
                                  lv_color_hex(on ? st->sel_bg : st->row_bg), 0);
    }
    /* 行对象记住自己当前绑的条目：点击时要靠它反查（+1 让 0 也能和 NULL 区分） */
    lv_obj_set_user_data(row->root, (void *)(intptr_t)(index + 1));
}

/** 视口槽位式重绑：只回收滚出视口的行，只给新进入视口的条目分配行槽 */
static void vlist_rebind(vlist_state_t *st, lv_obj_t *list, bool force)
{
    int32_t scroll_y = lv_obj_get_scroll_y(list);
    if (scroll_y < 0) {
        scroll_y = 0;
    }

    const uint32_t ih = (uint32_t)st->item_height;
    uint32_t first = (uint32_t)scroll_y / ih;

    /* 防御：视口已完全越过末尾，全部隐藏 */
    if (first >= st->item_count) {
        for (uint32_t i = 0; i < st->row_count; i++) {
            lv_obj_set_flag(st->rows[i].root, LV_OBJ_FLAG_HIDDEN, true);
            st->row_indices[i] = VLIST_NO_INDEX;
        }
        st->last_first = VLIST_NO_INDEX;
        st->last_last = VLIST_NO_INDEX;
        return;
    }

    uint32_t last = ((uint32_t)scroll_y + (uint32_t)st->viewport_h - 1) / ih;
    if (last >= st->item_count) {
        last = st->item_count - 1;
    }

    /* 滚动不到一格时（手指慢慢拖），视口覆盖的条目没变：行对象是列表的子对象，
       位置会跟着容器一起平移，这里什么都不用做。省掉的就是"每个滚动事件都
       重扫一遍行槽 + 重新 set_text 造成的行内重绘"。 */
    if (!force && first == st->last_first && last == st->last_last) {
        return;
    }
    st->last_first = first;
    st->last_last = last;

    /* 第一步：回收滚出视口的行 */
    for (uint32_t i = 0; i < st->row_count; i++) {
        const uint32_t idx = st->row_indices[i];
        if (idx != VLIST_NO_INDEX && (idx < first || idx > last)) {
            lv_obj_set_flag(st->rows[i].root, LV_OBJ_FLAG_HIDDEN, true);
            st->row_indices[i] = VLIST_NO_INDEX;
        }
    }

    /* 第二步：为 [first, last] 里每个缺行的条目分配一个空闲行槽 */
    for (uint32_t index = first; index <= last; index++) {
        vlist_row_t *row = NULL;
        for (uint32_t i = 0; i < st->row_count; i++) {
            if (st->row_indices[i] == index) {
                row = &st->rows[i];
                break;
            }
        }

        if (row != NULL) {
            if (force) {
                vlist_bind_row(st, row, index);   /* 位置本来就对，只换内容 */
            }
            continue;
        }

        for (uint32_t i = 0; i < st->row_count; i++) {
            if (st->row_indices[i] != VLIST_NO_INDEX) {
                continue;
            }
            row = &st->rows[i];
            lv_obj_set_flag(row->root, LV_OBJ_FLAG_HIDDEN, false);
            /* 卡片在行节距内垂直居中：上边留 (item_height - row_height)/2 */
            const lv_coord_t y_off = (st->item_height - st->row_height) / 2;
            lv_obj_set_pos(row->root, 0,
                           (lv_coord_t)((int32_t)index * st->item_height + y_off));
            st->row_indices[i] = index;
            vlist_bind_row(st, row, index);
            break;
        }

        if (row == NULL) {
            /* 池子耗尽：池 = 可见行数 + 2，正常不会发生 */
            ESP_LOGW(TAG, "行槽耗尽 first=%u last=%u", (unsigned)first, (unsigned)last);
            break;
        }
    }
}

static void vlist_delete_cb(lv_event_t *event)
{
    lv_obj_t *list = lv_event_get_current_target(event);
    if (lv_event_get_target(event) != list) return;
    vlist_state_t *state = vlist_state(list);
    lv_obj_set_user_data(list, NULL);
    lv_free(state->row_indices);
    lv_free(state->rows);
    lv_free(state);
}

static void vlist_scroll_event_cb(lv_event_t *e)
{
    lv_obj_t *list = lv_event_get_current_target(e);
    vlist_rebind(vlist_state(list), list, false);
}

/* 行被点：反查它当前绑定的条目，交给外部回调 */
static void vlist_click_event_cb(lv_event_t *e)
{
    lv_obj_t *list = lv_event_get_current_target(e);
    vlist_state_t *st = vlist_state(list);
    lv_obj_t *row = lv_event_get_target(e);
    if (st == NULL || row == NULL || st->selected_cb == NULL) {
        return;
    }

    /* 点击可能落在行容器或冒泡上来，统一找到带 user_data 的那一层 */
    const void *ud = lv_obj_get_user_data(row);
    if (ud == NULL && lv_obj_get_parent(row) != NULL) {
        row = lv_obj_get_parent(row);
        ud = lv_obj_get_user_data(row);
    }
    if (ud == NULL) {
        return;
    }

    const uint32_t index = (uint32_t)(intptr_t)ud - 1u;
    if (index >= st->item_count) {
        return;
    }
    st->selected = (int32_t)index;
    st->selected_cb(index, st->user_data);
}

/* 行被长按：反查条目下标交给外部（列表页用它进入多选模式） */
static void vlist_long_press_event_cb(lv_event_t *e)
{
    lv_obj_t *list = lv_event_get_current_target(e);
    vlist_state_t *st = vlist_state(list);
    lv_obj_t *row = lv_event_get_target(e);
    if (st == NULL || row == NULL || st->long_press_cb == NULL) {
        return;
    }

    const void *ud = lv_obj_get_user_data(row);
    if (ud == NULL && lv_obj_get_parent(row) != NULL) {
        row = lv_obj_get_parent(row);
        ud = lv_obj_get_user_data(row);
    }
    if (ud == NULL) {
        return;
    }

    const uint32_t index = (uint32_t)(intptr_t)ud - 1u;
    if (index >= st->item_count) {
        return;
    }
    st->long_press_cb(index, st->user_data);
}

lv_obj_t *virtual_list_create(lv_obj_t *parent, const virtual_list_cfg_t *cfg,
                              uint32_t item_count, const void *data,
                              uint32_t item_size,
                              virtual_list_bind_cb_t bind_cb, void *user_data)
{
    if (parent == NULL || cfg == NULL || bind_cb == NULL || cfg->item_height <= 0 ||
        cfg->row_height <= 0 || cfg->row_height > cfg->item_height || item_size == 0) {
        ESP_LOGE(TAG, "参数非法：item_h=%d row_h=%d item_size=%u",
                 (int)(cfg ? cfg->item_height : -1), (int)(cfg ? cfg->row_height : -1),
                 (unsigned)item_size);
        return NULL;
    }

    size_t content_h = (size_t)item_count * (size_t)cfg->item_height;
    if (content_h > VLIST_MAX_CONTENT_H) {
        const uint32_t max_items = (uint32_t)(VLIST_MAX_CONTENT_H / cfg->item_height);
        ESP_LOGW(TAG, "条目太多（%u × %d px 超出坐标范围），只显示前 %u 条",
                 (unsigned)item_count, (int)cfg->item_height, (unsigned)max_items);
        item_count = max_items;
        content_h = (size_t)item_count * (size_t)cfg->item_height;
    }

    /* 列表容器：竖向可滚动、原生滚动条、透明底（整页黑底由外层负责） */
    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, cfg->w, cfg->h);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    /* 开惯性（松手后继续减速滑行）、关弹性回弹（不越界弹回）：
       惯性滑行期间的每个滚动事件只重绑跨过行边界的行槽，虚拟列表扛得住。 */
    lv_obj_set_scroll_momentum(list, true);
    lv_obj_set_scroll_elastic(list, false);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);

    vlist_state_t *st = lv_malloc(sizeof(*st));
    if (st == NULL) {
        ESP_LOGE(TAG, "状态结构申请失败");
        lv_obj_delete(list);
        return NULL;
    }
    memset(st, 0, sizeof(*st));
    st->last_first = VLIST_NO_INDEX;
    st->last_last = VLIST_NO_INDEX;
    st->data = data;
    st->item_size = item_size;
    st->item_count = item_count;
    st->item_height = cfg->item_height;
    st->row_height = cfg->row_height;
    st->viewport_h = cfg->h;
    st->text_w = cfg->w - cfg->pad_left - cfg->pad_right - cfg->icon_width;
    st->bind_cb = bind_cb;
    st->selected_cb = NULL;
    st->user_data = user_data;
    st->selected = -1;
    st->marquee = true;
    st->select_mode = false;
    st->sel_flags = NULL;
    st->long_press_cb = NULL;
    st->row_bg = cfg->row_bg;
    st->sel_bg = MUSIC_SELECTED;
    if (st->text_w < 1) {
        st->text_w = cfg->w;
    }
    lv_obj_set_user_data(list, st);

    /* 透明占位：把真实内容高度撑开，滚动条与惯性才正常 */
    lv_obj_t *ph = lv_obj_create(list);
    lv_obj_remove_style_all(ph);
    lv_obj_set_size(ph, 1, (lv_coord_t)content_h);
    lv_obj_set_pos(ph, 0, 0);
    lv_obj_set_style_bg_opa(ph, LV_OPA_TRANSP, 0);
    lv_obj_set_flag(ph, LV_OBJ_FLAG_SCROLLABLE, false);
    lv_obj_set_clickable(ph, false);
    st->placeholder = ph;

    /* 行槽池 = 可见行数 + 2（上下各留一行缓冲，快速滑动时不露空） */
    st->row_count = (uint32_t)((cfg->h + cfg->item_height - 1) / cfg->item_height) + 2u;
    st->rows = lv_malloc(sizeof(vlist_row_t) * st->row_count);
    st->row_indices = lv_malloc(sizeof(uint32_t) * st->row_count);
    if (st->rows == NULL || st->row_indices == NULL) {
        ESP_LOGE(TAG, "行槽申请失败");
        lv_free(st->rows);
        lv_free(st->row_indices);
        lv_free(st);
        lv_obj_delete(list);
        return NULL;
    }

    const lv_font_t *font = (cfg->font != NULL) ? cfg->font
                                                : lv_obj_get_style_text_font(list, 0);
    const lv_coord_t line_h = lv_font_get_line_height(font);

    for (uint32_t i = 0; i < st->row_count; i++) {
        /* 卡片：定位靠内容坐标，点击目标就是它自己 */
        lv_obj_t *root = lv_obj_create(list);
        lv_obj_remove_style_all(root);
        lv_obj_set_size(root, cfg->w, cfg->row_height);
        lv_obj_set_style_bg_color(root, lv_color_hex(cfg->row_bg), 0);
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(root, cfg->row_radius, 0);
        lv_obj_set_style_pad_left(root, cfg->pad_left, 0);
        lv_obj_set_style_pad_right(root, cfg->pad_right, 0);
        lv_obj_set_flag(root, LV_OBJ_FLAG_SCROLLABLE, false);
        lv_obj_set_scrollbar_mode(root, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_clickable(root, true);
        lv_obj_set_flag(root, LV_OBJ_FLAG_EVENT_BUBBLE, true);

        /* 图标：固定左侧，不拦截点击 */
        lv_obj_t *icon = lv_label_create(root);
        lv_label_set_text(icon, "");
        lv_obj_set_style_text_font(icon, cfg->icon_font ? cfg->icon_font : font, 0);
        if (cfg->icon_width > 6) lv_obj_set_width(icon, cfg->icon_width - 6);
        lv_obj_set_style_text_align(icon, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(icon, lv_color_hex(UI_THEME(0xF2F6FA, MUSIC_WHITE)), 0);
        lv_obj_align(icon, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_set_clickable(icon, false);

        /* 文本：一行，超长走循环跑马灯；高度必须等于真实行高，
           否则会触发 lv_label 的纵向滚动分支（文字上下晃） */
        lv_obj_t *text = lv_label_create(root);
        lv_obj_set_width(text, st->text_w);
        lv_obj_set_height(text, line_h);
        lv_label_set_long_mode(text, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
        lv_obj_set_style_text_font(text, font, 0);
        lv_obj_set_style_text_color(text, lv_color_hex(UI_THEME(0xF2F6FA, MUSIC_WHITE)), 0);
        lv_obj_set_style_text_align(text, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_anim_duration(text, cfg->marquee_ms, 0);
        lv_obj_align(text, LV_ALIGN_LEFT_MID, cfg->icon_width, 0);
        lv_obj_set_clickable(text, false);

        st->rows[i].root = root;
        st->rows[i].icon = icon;
        st->rows[i].text = text;
        st->row_indices[i] = VLIST_NO_INDEX;

        /* 初始隐藏：没绑数据的槽停在 (0,0) 会叠在第一行上 */
        lv_obj_set_flag(root, LV_OBJ_FLAG_HIDDEN, true);
    }

    lv_obj_add_event_cb(list, vlist_delete_cb, LV_EVENT_DELETE, NULL);
    lv_obj_add_event_cb(list, vlist_scroll_event_cb, LV_EVENT_SCROLL, NULL);
    lv_obj_add_event_cb(list, vlist_click_event_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(list, vlist_long_press_event_cb, LV_EVENT_LONG_PRESSED, NULL);

    vlist_rebind(st, list, true);   /* 渲染首屏 */
    ESP_LOGI(TAG, "虚拟列表：%u 项 × %d px（行槽 %u，可视高 %d）",
             (unsigned)item_count, (int)cfg->item_height, (unsigned)st->row_count,
             (int)cfg->h);
    return list;
}

void virtual_list_scroll_to_index(lv_obj_t *list, uint32_t index,
                                  lv_anim_enable_t anim)
{
    vlist_state_t *st = vlist_state(list);
    if (st == NULL || st->item_count == 0) {
        return;
    }
    if (index >= st->item_count) {
        index = st->item_count - 1;
    }
    lv_obj_scroll_to_y(list, (int32_t)(index * (uint32_t)st->item_height), anim);
}

void virtual_list_refresh(lv_obj_t *list)
{
    vlist_state_t *st = vlist_state(list);
    if (st == NULL) {
        return;
    }
    vlist_rebind(st, list, true);
}

void virtual_list_set_marquee(lv_obj_t *list, bool enable)
{
    vlist_state_t *st = vlist_state(list);
    if (st == NULL) {
        return;
    }
    /* 状态没变就直接返回：暂停跑马灯挂在每个 SCROLL 事件上，这里若每次都
       遍历一遍行槽改长模式，会让滚动本身变得很重（每个 label 都要重排重绘） */
    if (st->marquee == enable) {
        return;
    }
    st->marquee = enable;
    for (uint32_t i = 0; i < st->row_count; i++) {
        lv_obj_t *text = st->rows[i].text;
        if (text == NULL) {
            continue;
        }
        /* 停滚时用 CLIP 而不是 DOTS：超长名字直接从边上裁掉，尾巴上不留省略号 */
        lv_label_set_long_mode(text, enable ? LV_LABEL_LONG_MODE_SCROLL_CIRCULAR
                                            : LV_LABEL_LONG_MODE_CLIP);
    }
}

uint32_t virtual_list_get_first_index(lv_obj_t *list)
{
    vlist_state_t *st = vlist_state(list);
    if (st == NULL || st->item_height <= 0) {
        return 0;
    }
    int32_t sy = lv_obj_get_scroll_y(list);
    if (sy < 0) {
        sy = 0;
    }
    return (uint32_t)sy / (uint32_t)st->item_height;
}

lv_coord_t virtual_list_get_item_height(lv_obj_t *list)
{
    vlist_state_t *st = vlist_state(list);
    return (st != NULL) ? st->item_height : 0;
}

int32_t virtual_list_get_index_at(lv_obj_t *list, lv_obj_t *row)
{
    vlist_state_t *st = vlist_state(list);
    if (st == NULL || row == NULL) {
        return -1;
    }
    const void *ud = lv_obj_get_user_data(row);
    if (ud == NULL) {
        return -1;
    }
    const uint32_t index = (uint32_t)(intptr_t)ud - 1u;
    return (index < st->item_count) ? (int32_t)index : -1;
}

int32_t virtual_list_get_selected(lv_obj_t *list)
{
    vlist_state_t *st = vlist_state(list);
    return (st != NULL) ? st->selected : -1;
}

void virtual_list_set_selected(lv_obj_t *list, int32_t index)
{
    vlist_state_t *st = vlist_state(list);
    if (st != NULL) {
        st->selected = index;
    }
}

void virtual_list_set_selected_cb(lv_obj_t *list, virtual_list_selected_cb_t cb)
{
    vlist_state_t *st = vlist_state(list);
    if (st != NULL) {
        st->selected_cb = cb;
    }
}

uint32_t virtual_list_row_count(lv_obj_t *list)
{
    vlist_state_t *st = vlist_state(list);
    return (st != NULL) ? st->row_count : 0;
}

void virtual_list_set_long_press_cb(lv_obj_t *list,
                                    virtual_list_long_press_cb_t cb)
{
    vlist_state_t *st = vlist_state(list);
    if (st != NULL) {
        st->long_press_cb = cb;
    }
}

void virtual_list_set_select(lv_obj_t *list, bool on, const uint8_t *flags)
{
    vlist_state_t *st = vlist_state(list);
    if (st == NULL) {
        return;
    }
    st->select_mode = on;
    st->sel_flags = on ? flags : NULL;
    vlist_rebind(st, list, true);   /* 强制重绑：把可见行的底色刷一遍 */
}

void virtual_list_repaint(lv_obj_t *list)
{
    vlist_state_t *st = vlist_state(list);
    if (st != NULL) {
        vlist_rebind(st, list, true);
    }
}
