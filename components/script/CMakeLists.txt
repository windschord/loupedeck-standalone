idf_component_register(SRCS "script_vm.c" "script_mods.c" "script_task.c" "script_host_esp.c" "script_store.c"
                            "script_alloc.c" "script_logbuf.c" "script_safe.c" "script_logfile.c"
                            "script_data.c" "script_datafile.c"
                       INCLUDE_DIRS "include"
                       REQUIRES json storage
                       PRIV_REQUIRES berry config actions crashlog loupedeck render esp_http_client esp-tls mbedtls esp_timer
                                     esp_event freertos log nvs_flash esp_system esp_app_format)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
