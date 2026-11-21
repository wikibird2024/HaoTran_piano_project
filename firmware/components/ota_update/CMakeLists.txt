idf_component_register(SRCS "ota_update.c"
                       INCLUDE_DIRS "include"
                       REQUIRES link_protocol
                       PRIV_REQUIRES net_wifi app_update esp_https_ota esp_http_client mbedtls esp_app_format bootloader_support)
