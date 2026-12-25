/* Host-test stub: the event base macros of config.h / config.c; posted events go nowhere. */
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef const char *esp_event_base_t;
#define ESP_EVENT_DECLARE_BASE(id) extern esp_event_base_t id
#define ESP_EVENT_DEFINE_BASE(id)  esp_event_base_t id = #id
static inline int esp_event_post(esp_event_base_t base, int32_t id, const void *data, size_t len, unsigned wait)
{
    (void)base; (void)id; (void)data; (void)len; (void)wait;
    return 0;
}
