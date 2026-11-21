idf_component_register(SRCS "ui.c"
                       INCLUDE_DIRS "include"
                       REQUIRES power_monitor
                       PRIV_REQUIRES esp_lcd esp_driver_spi esp_driver_i2c esp_driver_ledc
                                     lvgl__lvgl espressif__esp_lvgl_port espressif__esp_lcd_st7796 espressif__esp_lcd_touch_ft5x06)
