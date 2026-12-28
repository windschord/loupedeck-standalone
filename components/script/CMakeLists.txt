idf_component_register(SRCS "script_vm.c" "script_mods.c" "script_task.c" "script_host_esp.c" "script_store.c"
                            "script_alloc.c" "script_logbuf.c" "script_safe.c" "script_times.c"
                            "script_data.c" "script_datafile.c"
                       INCLUDE_DIRS "include"
                       REQUIRES cjson storage
                       PRIV_REQUIRES berry config actions crashlog services spotify loupedeck render esp_http_client esp-tls mbedtls esp_timer
                                     esp_event freertos log nvs_flash nvskeep esp_system)

if(CONFIG_LDP_TEST_DEFAULTS)
    target_add_binary_data(${COMPONENT_LIB} "test_defaults/main.be" TEXT)
endif()

# Picolibc has no times() (clock() would always fail): script_times.c provides it; -u keeps the libc stub from winning.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u times")

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
