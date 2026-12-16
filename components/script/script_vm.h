/*
 * Thin wrapper around one Berry VM + the `ld`/`net` native modules.
 * NOT thread-safe: every function must be called from the single script task.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "script_host.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { SA_NIL = 0, SA_BOOL, SA_INT, SA_REAL, SA_STR } script_arg_type_t;
typedef struct {
    script_arg_type_t t;
    union { int b; int64_t i; double r; const char *s; } v;
} script_arg_t;

void script_vm_set_host(const script_host_t *h);
/** Per-call wall-clock budget for pure VM time (time inside net.* calls is not counted). Default 3000 ms. */
void script_vm_set_budget(uint32_t ms);
/** Create a fresh VM (closing an existing one). */
bool script_vm_open(void);
void script_vm_close(void);
void script_vm_abandon(void);
bool script_vm_is_open(void);

/** Compile and run `src` at top level. 0 = ok, else err gets "Type: message". */
int script_vm_run(const char *name, const char *src, size_t len, char *err, size_t err_len);
/** Call global function `fn`. 0 ok, 1 = no such function (not an error for event hooks), -1 = exception. */
int script_vm_call(const char *fn, const script_arg_t *args, int nargs, char *err, size_t err_len);
bool script_vm_has(const char *fn);

/** Used by blocking natives: time spent waiting on the network does not count against the budget. */
void script_vm_extend_deadline(uint32_t ms);
/** Feed program output (print) into the host log, one line at a time. */
void script_vm_write(const char *buf, size_t len);

/** Registers the `ld` and `net` modules (script_mods.c). */
extern const struct bntvmodule be_native_module_ld;
extern const struct bntvmodule be_native_module_net;
const script_host_t *script_vm_host(void);
/** Heartbeat timeouts raised during the current/last call (a script that swallows them keeps counting). */
uint32_t script_vm_timeouts(void);

#ifdef __cplusplus
}
#endif
