idf_component_register(SRCS "settings_json.c" "settings_store.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES json nvs_flash)
