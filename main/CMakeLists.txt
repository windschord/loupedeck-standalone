idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES nvs_flash esp_event esp_netif loupedeck netif_eth config actions render webui script)
