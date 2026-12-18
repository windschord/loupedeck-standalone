/*
 * Fixed-size ring of script log lines (pure data structure: no locking, no ESP-IDF; the caller serializes).
 * Sequence numbers start at 1 and only grow while the device runs; after a restart they start over, so a client
 * that remembers `since` from the previous boot sends a value larger than the current head
 * (script_logbuf_first() then restarts from the oldest line that is still available).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define SCRIPT_LOG_ENTRIES 64
#define SCRIPT_LOG_LEN     160

typedef struct {
    uint32_t seq;
    uint32_t t_ms;
    char msg[SCRIPT_LOG_LEN];
} script_log_entry_t;

typedef struct {
    script_log_entry_t *e;          /* SCRIPT_LOG_ENTRIES slots */
    uint32_t seq;                   /* last used sequence number (= head) */
} script_logbuf_t;

void script_logbuf_push(script_logbuf_t *lb, uint32_t t_ms, const char *line);
/** First sequence number to deliver for a client that has seen everything up to `since`. */
uint32_t script_logbuf_first(const script_logbuf_t *lb, uint32_t since);
/** Copy entry `seq` into *out. False if it was overwritten (or never existed). */
bool script_logbuf_get(const script_logbuf_t *lb, uint32_t seq, script_log_entry_t *out);
