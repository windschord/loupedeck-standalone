idf_component_register(SRCS "webui.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_http_server
                       PRIV_REQUIRES config actions render loupedeck netif_eth json esp_timer esp_app_format esp_system log littlefs
                       EMBED_TXTFILES "www/index.html")
