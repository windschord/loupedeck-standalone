idf_component_register(SRCS "netif_eth.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_event esp_netif
                       PRIV_REQUIRES esp_eth driver esp_driver_gpio mdns log)
