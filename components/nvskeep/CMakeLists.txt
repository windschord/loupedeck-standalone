idf_component_register(SRCS "nvs_keep.c" "nvs_save.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common
                       PRIV_REQUIRES nvs_flash esp_partition esp_rom freertos log)

# nvs_keep.c watches what the NVS library does with the flash
foreach(f read read_raw write write_raw erase_range)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_partition_${f}" "-u __wrap_esp_partition_${f}")
endforeach()

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
