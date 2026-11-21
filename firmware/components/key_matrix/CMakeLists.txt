idf_component_register(SRCS "key_matrix.c"
                       INCLUDE_DIRS "include"
                       REQUIRES key_logic
                       PRIV_REQUIRES esp_driver_gpio esp_driver_gptimer esp_driver_spi esp_timer)
