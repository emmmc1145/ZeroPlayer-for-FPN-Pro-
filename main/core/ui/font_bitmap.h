#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 取模位图字体（lv_font_conv 的二进制格式），运行时从 TF 卡加载。
 *
 * 放在卡上而不是编进固件：26px 两级汉字 3760 字形有 600KB，固件分区只剩 9%，
 * 而卡上有几十 MB。文件由仓库根目录的 gen_font_bin.js 生成：
 *     node gen_font_bin.js      ->  fonts/ui26.bin
 * 拷到卡的 /sdcard/fonts/ui26.bin 即可（路径见 CONFIG_FONT_BITMAP_PATH）。
 *
 * @return 字体指针；卡上文件缺失/格式不对时返回 NULL（调用方自己退回其它字体）
 */
const lv_font_t *font_bitmap_get(void);

/** 提前加载（开机调一次，把 3.3MB 字体文件的解析时间从"第一次进列表"挪到启动时） */
void font_bitmap_preload(void);

/** 释放（一般不用调，随进程活着） */
void font_bitmap_release(void);

#ifdef __cplusplus
}
#endif
