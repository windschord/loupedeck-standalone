idf_component_register(SRCS "spotify.c" "spotify_core.c" "spotify_view_core.c"
                       INCLUDE_DIRS "include"
                       REQUIRES cjson services
                       PRIV_REQUIRES config esp_timer freertos log heap)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
