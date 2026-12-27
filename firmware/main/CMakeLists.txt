idf_component_register(SRCS "main.c" "console.c" "drive.c" "settings.c"
                       PRIV_REQUIRES board config ui scope_proto esp_app_format esp_timer
                                     esp_psram fatfs nvs_flash wear_levelling)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=tud_msc_test_unit_ready_cb")
