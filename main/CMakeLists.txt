idf_component_register(SRCS "main.c" "sd_wait.c"
                       INCLUDE_DIRS "."
                       REQUIRES nvs_flash esp_event esp_netif loupedeck netif_eth config actions render webui script storage crashlog services spotify auth pclink upgrade esp_app_format)

include(${CMAKE_CURRENT_LIST_DIR}/../cmake/ld_strict.cmake)
ld_strict_warnings()
