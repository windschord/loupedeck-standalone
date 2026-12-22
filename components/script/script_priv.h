#pragma once
#include <stdbool.h>
#include "script_data.h"
#include "script_host.h"

void script_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void script_log_line(const char *line);
void script_mark_dirty(void);          /* overlay changed: redraw after the current handler */
void script_clear_dirty(void);
void script_set_tick_ms(int ms);
void script_native_enter(const char *name);        /* a (possibly slow) native call is in progress: supervisor grace period is longer */
void script_native_leave(void);

/* ld.save() / ld.load(), script_datafile.c */
script_data_result_t script_data_store(const char *name, const char *json);     /* json NULL: delete */
script_data_result_t script_data_fetch(const char *name, char **json);          /* see script_data_get() */
void script_data_new_vm(void);          /* the running script is gone: ld.save() works again after script_data_clear() */

extern const script_host_t SCRIPT_ESP_HOST;
