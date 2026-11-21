idf_component_register(SRCS "app_main.c" "app_state.c" "router_task.c" "link_service.c" "log_forward.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES key_logic key_matrix note_router link_protocol link_usb link_ble
                                     ota_update power_monitor settings sound_engine ui
                                     json nvs_flash app_update esp_timer esp_system)
