idf_component_register(SRCS "main.c" "console.c" "drive.c" "settings.c"
                       PRIV_REQUIRES board config ui scope_proto esp_app_format esp_timer
                                     esp_psram fatfs nvs_flash wear_levelling)
