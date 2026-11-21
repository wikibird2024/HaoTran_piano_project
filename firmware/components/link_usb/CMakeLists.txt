idf_component_register(SRCS "link_usb.c"
                       INCLUDE_DIRS "include"
                       REQUIRES note_router
                       PRIV_REQUIRES espressif__esp_tinyusb)
