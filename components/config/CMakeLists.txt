idf_component_register(SRCS "config.c" "config_validate.c" "config_format.c" "config_history.c" "flash_migrate.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_event cjson storage
                       PRIV_REQUIRES littlefs esp_partition log)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
