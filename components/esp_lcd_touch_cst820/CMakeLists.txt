# CST820 触摸控制器驱动（本地组件，移植自 night-player 项目）
#
# esp_driver_gpio 为显式依赖：本驱动直接调用 gpio_config / gpio_reset_pin /
# gpio_set_level / gpio_isr_handler_remove 来配置 RST 与 INT 脚。
# IDF 6.0 起旧 `driver` 组件不再转发 esp_driver_gpio，必须自己声明。
idf_component_register(SRCS "esp_lcd_touch_cst820.c"
                       INCLUDE_DIRS "include"
                       REQUIRES "esp_lcd_touch"
                       PRIV_REQUIRES "esp_driver_gpio")
