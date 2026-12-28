idf_component_register(SRCS "auth_core.c" "auth_store.c" "auth_reset.c" "auth_crypto_esp.c" "auth_service.c" "auth_screen.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common
                       PRIV_REQUIRES mbedtls esp_timer freertos log esp_hw_support bootloader_support nvs_flash nvskeep)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
