idf_component_register(SRCS "render.c"
                       INCLUDE_DIRS "include"
                       REQUIRES config
                       PRIV_REQUIRES lvgl esp_timer log)
