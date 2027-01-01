# main 组件：应用装配 + 硬件层 + LVGL 移植层 + 界面 + 音频播放
#
# REQUIRES 里必须显式列出本工程用到的 IDF 组件（新增 #include 时同步补）：
#   esp_lcd                  面板 IO / panel 相关头文件
#   esp_driver_spi           spi_bus_initialize / QSPI 总线
#   esp_driver_gpio          VCI_EN 电源使能脚、CS43131 复位脚
#   esp_driver_i2c           CS43131 走的 I2C1 控制通道
#   esp_driver_i2s           I2S1 输出通道（32bit slot 喂 DAC）
#   esp_timer                LVGL tick 直接读硬件时间 + SD 吞吐计时
#   esp_mm                   绘制缓冲放在 PSRAM 时需要 esp_cache_msync 回写 cache
#   nvs_flash                音量存档（namespace "audio"，键 "vol"）
#   lvgl                     LVGL 8.4.0（components/lvgl）
#   esp_lvgl_adapter         Espressif LVGL 适配器（本地 vendored 组件）
#   esp_lcd_qspi_amoled      CO5300 面板驱动（本地组件）
#   esp_driver_sdmmc         sdmmc_host_* / SDMMC_HOST_DEFAULT（S31 只在
#                            legacy 头里，IDF 6.1 仍随组件公开）
#   sdmmc                    sdmmc_card_t / sdmmc_read_sectors
#   fatfs                    esp_vfs_fat_sdmmc_mount / esp_vfs_fat_info
#   espaudiocore             多格式音频解码库（本地 C++ 组件）
#   esp_lcd_touch            触摸控制器公共层（本地组件，建 POINTER 输入设备）
#   esp_lcd_touch_cst820     CST820 驱动（本地组件，I²C0 0x15）
#   esp_new_jpeg             软件 JPEG 解码（托管组件 1.0.x）：封面等静态图
#   esp_driver_jpeg          S31 硬件 JPEG codec：只留给 MJPEG 视频解码，
#                            静态封面不走它（见 core/music/cover_art.c 头注释）
idf_component_register(
    SRCS
        "main.c"
        "core/hardware/display.c"
        "core/hardware/sd_card.c"
        "core/hardware/usb_disk.c"
        "core/hardware/usb_audio.c"
        "core/hardware/touch.c"
        "core/hardware/keys.c"
        "core/hardware/board_clock.c"
        "core/hardware/audio/audio_out.c"
        "core/hardware/audio/cs43131.c"
        "core/music/music_player.c"
        "core/music/local_eq.c"
        "core/music/cover_art.c"
                "core/music/cover_extract.c"
        "core/music/lyrics.c"
        "core/music/volume_control.c"
        "core/ui/font_ttf.c"
        "core/ui/font_bitmap.c"
        "core/ui/glyph_prewarm.c"
        "core/ui/lyrics_style.c"
        "core/ui/lvgl_port.c"
        "ui/virtual_list.c"
        "ui/app_ui.c"
        "ui/quick_panel.c"
        "ui/player_ui.c"
        "ui/turntable.c"
        "ui/local_eq_ui.c"
        "ui/press_feedback.c"
        "ui/font_demo.c"
        "ui/volume_ui.c"
        "core/music/spectrum.c" "ui/spectrum_ui.c" "ui/lyrics_ui.c" "ui/lyrics_bg.c" "ui/list_ui.c"
        "ui/menu_ui.c"
        "ui/reader_ui.c"
        "ui/menu_list_ui.c"
        "ui/settings_ui.c"
        "ui/clock_ui.c"
        "ui/settings_volume_ui.c"
        "ui/music_palette.c"
        "ui/settings_display_ui.c"
                "ui/scan_ui.c"
        "ui/font_menu_30.c"
        "core/network/wifi_mgr.c"
        "core/network/wireless_mode.c"
        "core/network/bt_music.c"
        "core/network/bt_receiver.c"
        "ui/bt_receiver_ui.c"
        "core/network/bt_encoder.c"
        "ui/bt_ui.c"
        "core/network/online_api.c"
        "core/network/online_stream.c"
        "core/network/online_login.c"
        "ui/wifi_ui.c"
        "ui/login_ui.c"
        "ui/online_ui.c"
    EMBED_FILES "ui/turntable.rgb565" "ui/tonearm.bin"
    INCLUDE_DIRS
        "."
    REQUIRES
        "esp_lcd"
        "esp_driver_spi"
        "esp_driver_gpio"
        "esp_driver_i2c"
        "esp_driver_i2s"
        "esp_timer"
        "esp_mm"
        "nvs_flash"
        "lvgl"
        "esp_lvgl_adapter"
        "esp_lcd_qspi_amoled"
        "esp_lcd_touch"
        "esp_lcd_touch_cst820"
        "esp_driver_sdmmc"
        "sdmmc"
        "fatfs"
        "espaudiocore"
        "esp_new_jpeg"
        "esp_driver_jpeg"
        "esp_wifi"
        "bt"
        "esp_audio_codec"
        "esp_netif"
        "esp_event"
        "esp_http_client"
        "esp-tls"
        "mbedtls"
        "lwip"
)

# LVGL 8.4 兼容层：业务代码里仍沿用 9.x 的命名，由 lvgl_compat.h 映射到 8.4 API。
# 用 GCC 的 -include 强制包含，避免每个 .c 都手动加一行 include。
target_compile_options(${COMPONENT_LIB} PRIVATE
    "$<$<COMPILE_LANGUAGE:C,CXX>:-include;${CMAKE_CURRENT_LIST_DIR}/core/ui/lvgl_compat.h>"
)

# Synchronous single-LUN access and host eject detection.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_component_get_property(usb_lib espressif__esp_tinyusb COMPONENT_LIB)
    # Keep the class driver and consumers on the same TinyUSB configuration.
    idf_component_get_property(tusb_lib espressif__tinyusb COMPONENT_LIB)
    foreach(lib ${tusb_lib} ${usb_lib} ${COMPONENT_LIB})
        target_compile_definitions(${lib} PRIVATE CFG_TUD_AUDIO=1 CFG_TUD_AUDIO_ENABLE_EP_OUT=1
            CFG_TUD_AUDIO_ENABLE_FEEDBACK_EP=1 CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX=584
            CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ=9216)
    endforeach()
    foreach(cb read10 write10 start_stop test_unit_ready)
        target_compile_definitions(${usb_lib} PRIVATE "tud_msc_${cb}_cb=default_msc_${cb}_cb")
    endforeach()
endif()
