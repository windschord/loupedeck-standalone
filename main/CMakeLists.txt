idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES nvs_flash esp_event esp_netif loupedeck netif_eth config actions render webui script services spotify auth pclink)

include(${CMAKE_CURRENT_LIST_DIR}/../cmake/ld_strict.cmake)
ld_strict_warnings()
