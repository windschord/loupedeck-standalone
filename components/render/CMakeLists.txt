idf_component_register(SRCS "render.c" "render_ttf.c"
                       INCLUDE_DIRS "include"
                       REQUIRES config
                       PRIV_REQUIRES lvgl esp_timer log)
