idf_component_register(SRCS "power_logic.c" "power_monitor.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_adc esp_timer)
