#pragma once
#include "nvs_keep.h"

/* nvs_keep.c: opens NVS (again) and repairs it (what nvs_keep_init() did before it also had to look for an interrupted save) */
esp_err_t nvs_keep_open(nvs_keep_result_t *result);
/* Did a read, write or erase of nvs fail since then, of whatever task? Then NVS must be opened again before anything counts. */
bool nvs_keep_failed(void);
