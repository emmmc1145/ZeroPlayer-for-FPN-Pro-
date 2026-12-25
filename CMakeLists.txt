# ESP32-S31 + LVGL 9.6.0 基础显示示例
#
# 组件目录：components/（IDF 会自动扫描）
#   - components/lvgl                  LVGL 9.6.0 本体（走 Kconfig 配置，不放 lv_conf.h）
#   - components/esp_lcd_qspi_amoled   CO5300 4 线 QSPI AMOLED 面板驱动（本地组件）
cmake_minimum_required(VERSION 3.22)

# ESP32-S31 是 ESP-IDF 6.1 起支持的 preview 目标。
# 在这里固定目标芯片，避免每次都要 `idf.py set-target esp32s31`
# （若想临时换目标，用 idf.py set-target 即可覆盖）。
set(IDF_TARGET "esp32s31")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32_s31_lvgl_demo)
