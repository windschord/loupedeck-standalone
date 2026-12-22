idf_component_register(SRCS "crashlog.c" "crash_panic.c" "crash_report.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES storage nvs_flash esp_system esp_timer esp_app_format esp_hw_support freertos log)

# crash_panic.c sees every panic before ESP-IDF prints it
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler" "-u __wrap_esp_panic_handler")

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
