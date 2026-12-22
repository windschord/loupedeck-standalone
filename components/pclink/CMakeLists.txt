idf_component_register(SRCS "pclink.c" "pl_crypto.c" "pl_crypto_mbedtls.c" "pl_proto.c" "pl_ws.c" "pl_token.c" "pl_ui.c" "pl_core.c"
                       INCLUDE_DIRS "include"
                       REQUIRES config cjson esp_netif storage
                       PRIV_REQUIRES netif_eth mdns lwip esp_timer esp_hw_support freertos log auth mbedtls nvs_flash)

# Firmware: HMAC / HKDF / X25519 come from mbedTLS 4 PSA (pl_crypto_mbedtls.c); the portable pl_soft_* code in pl_crypto.c is only
# the host-test implementation. Needs the Curve25519 curve (sdkconfig.defaults); HMAC / HKDF are built on psa_mac_*.
target_compile_definitions(${COMPONENT_LIB} PRIVATE PL_CRYPTO_MBEDTLS=1)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ld_strict.cmake)
ld_strict_warnings()
