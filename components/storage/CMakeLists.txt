idf_component_register(SRCS "storage.c" "storage_fs.c" "storage_autosave.c" "sd_message.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES fatfs sdmmc esp_driver_sdmmc esp_driver_gpio esp_timer esp_system log)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
