idf_component_register(SRCS "actions.c" "act_http.c" "act_mqtt.c" "mqtt_value.c" "act_wol.c" "act_page.c" "act_script.c" "act_pc.c"
                       INCLUDE_DIRS "include"
                       REQUIRES cjson esp_event
                       PRIV_REQUIRES config pclink esp_http_client mqtt esp-tls mbedtls lwip log)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
