idf_component_register(SRCS "netif_eth.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_event esp_netif
                       PRIV_REQUIRES esp_eth ip101 esp_driver_gpio mdns esp_timer log)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
