idf_component_register(SRCS "ui.c" "fonts.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common
                       PRIV_REQUIRES board heap)
