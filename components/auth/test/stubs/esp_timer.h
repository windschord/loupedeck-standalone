/* Host-test stub: the test sets the time and calls the timer itself. */
#pragma once
#include <stdint.h>
#include "esp_err.h"
typedef struct { void (*callback)(void *); const char *name; } esp_timer_create_args_t;
typedef const esp_timer_create_args_t *esp_timer_handle_t;
int64_t esp_timer_get_time(void);
esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out);
static inline esp_err_t esp_timer_start_periodic(esp_timer_handle_t t, uint64_t us) { (void)t; (void)us; return ESP_OK; }
