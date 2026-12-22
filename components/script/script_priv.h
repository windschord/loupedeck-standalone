#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "script_host.h"

void script_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void script_log_line(const char *line);
void script_mark_dirty(void);          /* overlay changed: redraw after the current handler */
void script_clear_dirty(void);
void script_set_tick_ms(int ms);
void script_native_enter(void);        /* a (possibly slow) native call is in progress: supervisor grace period is longer */
void script_native_leave(void);
extern const script_host_t SCRIPT_ESP_HOST;
/** Config generation of the item (event / action / tick / load) the script task ran last or is running now (0 only
 *  until the first item). net.mqtt is delivered only if the MQTT client belongs to this generation (script_gate.h).
 *  Script task only: the value is not reset when an item ends. */
uint32_t script_item_cfg_gen(void);
