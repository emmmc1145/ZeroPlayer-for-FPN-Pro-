/**
 * @file virtual_list.h
 * @brief 通用虚拟滚动列表（移植自 night-player 的 core/ui/virtual_list.c）
 *
 * 针对"条目数上百、样式高度一致（卡片 + 一行文字）"的场景：
 * 只创建「可见行数 + 2」个行槽循环复用，滚动时把滚出视口的行重新绑到
 * 另一端新进入视口的条目上，从而用固定数量的控件承载任意多数据。
 *
 * 做法要点（与参考实现一致）：
 *   - 用一个透明占位对象把真实内容高度撑开，滚动条/惯性/边界夹取全交给 LVGL；
 *   - 行槽锚定在内容坐标（index × item_height），滚动时 LVGL 整体平移内容，
 *     仍留在视口内的行完全不动（文本、跑马灯动画都保留）；
 *   - 每跨一个 item_height 只重绑 1 行，不是整屏重绑。
 *
 * 限制：`item_count * item_height` 必须小于 LV_COORD_MAX，超了会被钳制并打告警。
 *
 * 所有函数都必须在持 LVGL 锁的上下文调用。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 行视图：一行 = 可选图标 + 文本 */
typedef struct {
    lv_obj_t *icon;   /* 左侧图标 label（LV_SYMBOL_*，空文本即不显示） */
    lv_obj_t *text;   /* 文本 label（跑马灯作用对象） */
} virtual_list_cell_t;

/** 条目绑定回调：把第 index 条数据填到行视图上
 *
 * 只改文本/颜色，不要动图标与文本的坐标、尺寸、字体（组件创建时已定死）。
 */
typedef void (*virtual_list_bind_cb_t)(virtual_list_cell_t *cell,
                                       uint32_t index,
                                       const void *item, void *user_data);

/** 点击回调：点中某行（行会先冒泡到列表组件，再由组件回调出去） */
typedef void (*virtual_list_selected_cb_t)(uint32_t index, void *user_data);

/** 长按回调：在行上按住约 400ms 触发（用于进入多选模式） */
typedef void (*virtual_list_long_press_cb_t)(uint32_t index, void *user_data);

/** 外观参数 */
typedef struct {
    const lv_font_t *font;   /* 行文字字体（NULL = LVGL 默认字体） */
    const lv_font_t *icon_font;
    lv_coord_t icon_width;
    uint32_t marquee_ms;
    lv_coord_t w;            /* 列表宽 */
    lv_coord_t h;            /* 列表高（可视区） */
    lv_coord_t item_height;  /* 行节距（含行间空隙） */
    lv_coord_t row_height;   /* 卡片高，<= item_height；空隙 = 两者之差 */
    lv_coord_t row_radius;   /* 卡片圆角 */
    lv_coord_t pad_left;     /* 卡片内左padding（图标/文字起点） */
    lv_coord_t pad_right;    /* 卡片内右padding */
    uint32_t row_bg;         /* 卡片底色（0xRRGGBB） */
} virtual_list_cfg_t;

/**
 * @brief 创建虚拟列表
 *
 * @param parent   父对象
 * @param cfg      外观参数（不可为 NULL；item_height 必须 >= row_height）
 * @param item_count 条目总数（0 也可，稍后可用 refresh 前重建）
 * @param data     条目数据首地址（连续存储，每条 item_size 字节；可为 NULL）
 * @param item_size 单条数据字节数
 * @param bind_cb  绑定回调（不可为 NULL）
 * @param user_data 传给回调的上下文
 * @return 列表对象；失败返回 NULL
 */
lv_obj_t *virtual_list_create(lv_obj_t *parent, const virtual_list_cfg_t *cfg,
                              uint32_t item_count, const void *data,
                              uint32_t item_size,
                              virtual_list_bind_cb_t bind_cb, void *user_data);

/** 滚动到指定条目（顶部对齐） */
void virtual_list_scroll_to_index(lv_obj_t *list, uint32_t index,
                                  lv_anim_enable_t anim);

/** 数据变了：按当前滚动位置重绑所有视口内行 */
void virtual_list_refresh(lv_obj_t *list);

/** 打开/关闭行文本的循环跑马灯（关闭时改成 DOTS 省略） */
void virtual_list_set_marquee(lv_obj_t *list, bool enable);

/** 当前第一个可见条目下标 */
uint32_t virtual_list_get_first_index(lv_obj_t *list);

/** 行节距（像素） */
lv_coord_t virtual_list_get_item_height(lv_obj_t *list);

/** 行对象对应的条目下标（未绑定返回 -1） */
int32_t virtual_list_get_index_at(lv_obj_t *list, lv_obj_t *row);

/** 当前选中条目（-1 = 无） */
int32_t virtual_list_get_selected(lv_obj_t *list);

/** 设置选中条目（仅记录，不渲染背景） */
void virtual_list_set_selected(lv_obj_t *list, int32_t index);

/** 注册点击回调 */
void virtual_list_set_selected_cb(lv_obj_t *list,
                                  virtual_list_selected_cb_t cb);

/** 行槽数量（可见数 + 2），调试用 */
uint32_t virtual_list_row_count(lv_obj_t *list);

/** 注册长按回调（长按某行时把该行条目下标回出来） */
void virtual_list_set_long_press_cb(lv_obj_t *list,
                                    virtual_list_long_press_cb_t cb);

/**
 * @brief 打开/关闭多选外观
 *
 * @param flags 与数据同下标的标记数组（非 0 = 选中）；on = false 时忽略
 *
 * 打开后每行卡片底色按 flags 变化，调用方改完 flags 调
 * virtual_list_repaint() 即可立刻看到效果。
 */
void virtual_list_set_select(lv_obj_t *list, bool on, const uint8_t *flags);

/** 立即按当前数据/标记重绘可见行（不重建对象） */
void virtual_list_repaint(lv_obj_t *list);

#ifdef __cplusplus
}
#endif
