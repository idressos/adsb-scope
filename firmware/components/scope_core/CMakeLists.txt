idf_component_register(SRCS "scope_core.c" "scope_http.c"
                       INCLUDE_DIRS "include"
                       REQUIRES scope_proto
                       PRIV_REQUIRES lwip)
