idf_component_register(SRCS "link_ble.c" "ble_midi_packet.c"
                       INCLUDE_DIRS "include"
                       REQUIRES note_router
                       PRIV_REQUIRES bt esp_timer)
