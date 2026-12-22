#pragma once
#include <stdbool.h>
#include "script_data.h"
#include "script_host.h"
#include "script_logbuf.h"

void script_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void script_log_line(const char *line);
void script_mark_dirty(void);          /* overlay changed: redraw after the current handler */
void script_clear_dirty(void);
void script_set_tick_ms(int ms);
void script_native_enter(const char *name);        /* a (possibly slow) native call is in progress: supervisor grace period is longer */
void script_native_leave(void);

/* the RAM log ring, for script_logfile.c */
uint32_t script_log_head(void);                     /* number of the newest line, 0 = none yet */
uint32_t script_log_oldest(void);                   /* oldest line that is still in the ring */
bool script_log_entry(uint32_t seq, script_log_entry_t *out);

/* ld.save() / ld.load(), script_datafile.c */
script_data_result_t script_data_store(const char *name, const char *json);     /* json NULL: delete */
char *script_data_fetch(const char *name);                                      /* malloc'd; NULL: not there */

extern const script_host_t SCRIPT_ESP_HOST;
