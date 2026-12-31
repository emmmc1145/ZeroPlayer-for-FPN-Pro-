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

# ESP-IDF 6.1.1, S31: restore multi-slot ACL after role switch (907b07a1a68).
# Compile a build-local copy so other projects keep their original SDK.
if(CONFIG_BT_CLASSIC_ENABLED AND IDF_VERSION_MAJOR EQUAL 6 AND IDF_VERSION_MINOR EQUAL 1)
    idf_component_get_property(bt_target bt COMPONENT_LIB)
    idf_component_get_property(bt_dir bt COMPONENT_DIR)
    set(acl_file "${bt_dir}/host/bluedroid/stack/btm/btm_acl.c")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${acl_file}")
    file(READ "${acl_file}" acl_text)
    set(anchor "BTM_SetLinkSuperTout (p->remote_addr, p->link_super_tout);")
    string(FIND "${acl_text}" "${anchor}" pos)
    if(NOT pos EQUAL -1 AND NOT acl_text MATCHES "btm_set_packet_types *[(]p, p->pkt_types_mask")
        string(REPLACE "${anchor}" "${anchor}
            btm_set_packet_types(p, p->pkt_types_mask ? p->pkt_types_mask : btm_cb.btm_acl_pkt_types_supported);" acl_text "${acl_text}")
        set(local_acl "${CMAKE_BINARY_DIR}/s31_acl.c")
        file(CONFIGURE OUTPUT "${local_acl}" CONTENT "${acl_text}" @ONLY)
        get_target_property(bt_sources ${bt_target} SOURCES)
        list(FILTER bt_sources EXCLUDE REGEX "(^|/)btm_acl[.]c$")
        set_property(TARGET ${bt_target} PROPERTY SOURCES "${bt_sources};${local_acl}")
    endif()
endif()
