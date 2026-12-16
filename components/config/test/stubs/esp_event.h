/* Host-test stub: config.h only needs the event base declaration macro. */
#pragma once
typedef const char *esp_event_base_t;
#define ESP_EVENT_DECLARE_BASE(id) extern esp_event_base_t id
