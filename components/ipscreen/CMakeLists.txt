idf_component_register(SRCS "ip_screen.c" "ip_screen_ui.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES netif_eth esp_timer freertos log)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
