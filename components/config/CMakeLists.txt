idf_component_register(SRCS "config.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_event json
                       PRIV_REQUIRES littlefs log)
