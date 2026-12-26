/* Host-test stub: the CRC-32 of the ROM (test_nvs_keep.c) */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C"
#endif
uint32_t esp_rom_crc32_le(uint32_t crc, uint8_t const *buf, uint32_t len);
