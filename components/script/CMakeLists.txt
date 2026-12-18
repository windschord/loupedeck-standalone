idf_component_register(SRCS "script_vm.c" "script_mods.c" "script_task.c" "script_host_esp.c" "script_store.c"
                            "script_alloc.c" "script_logbuf.c" "script_safe.c" "script_gate.c"
                       INCLUDE_DIRS "include"
                       REQUIRES json
                       PRIV_REQUIRES berry config actions loupedeck render esp_http_client esp-tls mbedtls esp_timer
                                     esp_event freertos log nvs_flash esp_system littlefs)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
