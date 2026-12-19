# CO5300 4 线 QSPI AMOLED 面板驱动（本地组件，非托管组件）
#
# 与托管版（esp_lcd_qspi_amoled 发布包）的差别：
#   1. 去掉 package_manager 的版本声明（那是组件管理器用的，本地组件不需要）
#   2. 版本号改用 target_compile_definitions 提供 —— 驱动源码里的启动日志会打印
#      ESP_LCD_QSPI_AMOLED_VER_MAJOR/MINOR/PATCH，托管版由 cu_pkg_define_version()
#      生成，本地组件必须自己定义，否则编译报 "undeclared"
idf_component_register(
    SRCS "esp_lcd_qspi_amoled.c"
    INCLUDE_DIRS "include"
    REQUIRES "esp_lcd"
    PRIV_REQUIRES "esp_driver_gpio"
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    "ESP_LCD_QSPI_AMOLED_VER_MAJOR=1"
    "ESP_LCD_QSPI_AMOLED_VER_MINOR=0"
    "ESP_LCD_QSPI_AMOLED_VER_PATCH=0"
)
