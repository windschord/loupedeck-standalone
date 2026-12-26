/* Host-test stub: the part of esp_partition.h that NVS and nvs_keep.c use, on a flash in RAM (test_nvs_keep.c) */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef enum { ESP_PARTITION_TYPE_APP = 0, ESP_PARTITION_TYPE_DATA = 1 } esp_partition_type_t;
typedef enum { ESP_PARTITION_SUBTYPE_DATA_NVS = 2, ESP_PARTITION_SUBTYPE_ANY = 0xff } esp_partition_subtype_t;
typedef struct {
    esp_partition_type_t type;
    esp_partition_subtype_t subtype;
    uint32_t address;
    uint32_t size;
    uint32_t erase_size;
    char label[17];
    bool encrypted;
    bool readonly;
} esp_partition_t;
typedef void *esp_blockdev_handle_t;
const esp_partition_t *esp_partition_find_first(esp_partition_type_t type, esp_partition_subtype_t subtype, const char *label);
esp_err_t esp_partition_read(const esp_partition_t *p, size_t at, void *dst, size_t size);
esp_err_t esp_partition_read_raw(const esp_partition_t *p, size_t at, void *dst, size_t size);
esp_err_t esp_partition_write(const esp_partition_t *p, size_t at, const void *src, size_t size);
esp_err_t esp_partition_write_raw(const esp_partition_t *p, size_t at, const void *src, size_t size);
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t at, size_t size);
#ifdef __cplusplus
}
#endif
