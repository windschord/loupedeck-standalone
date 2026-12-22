/* Host-test stub: script_store.c asks the flash for its free space; the pure name rules under test never do. */
#pragma once
#include <stddef.h>
#include "esp_err.h"
static inline esp_err_t esp_littlefs_info(const char *label, size_t *total, size_t *used)
{
    (void)label; (void)total; (void)used;
    return ESP_FAIL;
}
