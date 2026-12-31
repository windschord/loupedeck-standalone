idf_component_register(SRCS "webui.c" "webui_util.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_http_server
                       PRIV_REQUIRES config actions render script services backup pclink loupedeck netif_eth cjson esp_timer esp_app_format esp_system log storage crashlog auth nvskeep lwip
                       EMBED_TXTFILES "www/index.html" "www/icons.js" "www/place.js" "www/drag.js"
                       EMBED_FILES "www/label.woff2")

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
