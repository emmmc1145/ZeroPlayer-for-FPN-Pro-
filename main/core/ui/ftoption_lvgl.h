/**
 * @file ftoption_lvgl.h
 * @brief 给 FreeType 用的定制配置头（把栈上渲染池从 16KB 压到 4KB）
 *
 * 为什么需要它 —— 这是"显示中文就反复重启"的根因：
 *
 * FreeType 的平滑光栅化器 `src/smooth/ftgrays.c` 里
 *   gray_raster_render() {
 *       TCell buffer[FT_MAX_GRAY_POOL];   // FT_RENDER_POOL_SIZE = 16384 字节
 *       ...
 *   }
 * 这块池子是**局部数组**，也就是开在调用者的栈上。单次 `FT_Render_Glyph()`
 * 就要 16KB 连续栈空间，叠上 LVGL 自己的绘制调用链（叠加图层/蒙版/文字解码），
 * 16KB 的任务栈直接被顶穿 → "A stack overflow in task LVGL has been detected"
 * → panic → 重启；只有真正画到汉字时才触发，所以表现为"插上卡就反复重启"。
 *
 * 压到 4KB 后：24px 汉字单行带光栅化的需求远小于 4KB；即使某个超宽字形不够，
 * ftgrays 会自动把它切成水平"带"分多次光栅化 —— **最终位图完全一样**，只是
 * 那个字形第一次渲染稍慢（之后走 LVGL 的字形缓存）。
 *
 * 注入方式（不要改成全局宏，只作用于 freetype 目标）：
 *   components/lvgl/env_support/cmake/esp.cmake 里
 *   `target_compile_definitions(freetype PUBLIC FT_CONFIG_OPTIONS_H="<本文件绝对路径>")`
 * FreeType 的 ftheader.h 看到 FT_CONFIG_OPTIONS_H 时就不再 include 默认的
 * <freetype/config/ftoption.h>，而是 include 这个文件 —— 所以下面必须先原样
 * 把默认配置 include 进来，再覆盖池子大小。
 */
#ifndef FTOPTION_LVGL_H
#define FTOPTION_LVGL_H

/* 先把 FreeType 官方默认配置完整拉进来（宏、特性开关都在里头） */
#include <freetype/config/ftoption.h>

/* 再只改这一个：栈上渲染池 16KB → 4KB */
#undef FT_RENDER_POOL_SIZE
#define FT_RENDER_POOL_SIZE 4096L

#endif /* FTOPTION_LVGL_H */
