idf_component_register(SRCS "render.c" "render_ttf.c"
                       INCLUDE_DIRS "include"
                       REQUIRES config storage
                       PRIV_REQUIRES lvgl esp_timer log)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
