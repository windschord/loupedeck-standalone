idf_component_register(SRCS "backup_core.c" "backup_crypto_esp.c"
                       INCLUDE_DIRS "include"
                       REQUIRES cjson services
                       PRIV_REQUIRES auth mbedtls)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
