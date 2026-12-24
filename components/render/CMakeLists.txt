idf_component_register(SRCS "render.c" "render_ttf.c" "render_text.c" "builtin_icons.c" "builtin_icons_data.c"
                       INCLUDE_DIRS "include"
                       REQUIRES config storage
                       PRIV_REQUIRES lvgl esp_timer log loupedeck)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
