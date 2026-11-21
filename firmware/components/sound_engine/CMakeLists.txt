idf_component_register(SRCS "sound_engine.c"
                       INCLUDE_DIRS "include"
                       REQUIRES note_router
                       PRIV_REQUIRES amy esp_driver_gpio heap)
