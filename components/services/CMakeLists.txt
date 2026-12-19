idf_component_register(SRCS "services.c" "svc_core.c" "svc_task.c"
                       INCLUDE_DIRS "include"
                       REQUIRES cjson
                       PRIV_REQUIRES actions config esp_http_client esp-tls mbedtls nvs_flash esp_timer freertos log)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
