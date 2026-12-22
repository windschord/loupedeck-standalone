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
bool script_vm_is_open(void);
/** Source file and line that is calling a native function right now. Only valid inside that call. 0 = unknown. */
int script_vm_caller(char *src, size_t len);
/** Where the script was that the last SCRIPT_VM_ABORTED stopped; returns the line. */
int script_vm_abort_place(char *src, size_t len);

/** Returned by script_vm_run / script_vm_call when the script ignored the timeout and the VM was discarded. */
#define SCRIPT_VM_ABORTED (-2)
/** After the budget has expired the heartbeat raises timeout_error; a script that is still running this long after
 *  it (it swallows the error) is stopped hard. */
#define SCRIPT_VM_SOFT_GRACE_MS 500
/** Max native -> Berry nesting (ld.include inside ld.include ...). Berry-internal re-entry (tostring etc.) is bounded
 *  by BE_STACK_TOTAL_MAX instead. */
#define SCRIPT_MAX_REENTRY 4

/** Compile and run `src` at top level. 0 = ok, -1 = error (err gets "Type: message"), SCRIPT_VM_ABORTED = VM lost. */
int script_vm_run(const char *name, const char *src, size_t len, char *err, size_t err_len);
/** Call global function `fn`. 0 ok, 1 = no such function (not an error for event hooks), -1 = exception,
 *  SCRIPT_VM_ABORTED = VM lost (reopen it). */
int script_vm_call(const char *fn, const script_arg_t *args, int nargs, char *err, size_t err_len);
bool script_vm_has(const char *fn);

/** ms the running call is past its deadline (0 if not running/not over). Safe to read from another task. */
uint32_t script_vm_overrun_ms(void);
/** Native modules that call back into Berry (ld.include): false if nesting is already SCRIPT_MAX_REENTRY deep. */
bool script_vm_reenter(void);
void script_vm_reenter_done(void);

/** Host-owned (malloc) buffers that stay live across a call into Berry code (net.http's response body while the result
 *  is converted). A hard stop longjmps past the C frames that would free them, so they are registered here and freed by
 *  script_vm_defer_release() on the normal path, or by the VM discard path otherwise. false: no slot (caller frees). */
bool script_vm_defer_free(void *p);
void script_vm_defer_release(void *p);     /* unregister and free */

/** Used by blocking natives: time spent waiting on the network does not count against the budget. */
void script_vm_extend_deadline(uint32_t ms);
/** Feed program output (print) into the host log, one line at a time. */
void script_vm_write(const char *buf, size_t len);

/** Registers the `ld`, `net` and `spotify` modules (script_mods.c). */
extern const struct bntvmodule be_native_module_ld;
extern const struct bntvmodule be_native_module_net;
extern const struct bntvmodule be_native_module_spotify;
extern struct bntvmodule be_native_module_json_front, be_native_module_json_stock;
void script_mods_init(void);
/** Nesting depth of a JSON text ([ and { outside strings); stops counting once it exceeds `max`. */
int script_json_depth(const char *text, int max);
#define SCRIPT_JSON_MAX_DEPTH 32
const script_host_t *script_vm_host(void);
/** Heartbeat timeouts raised during the current/last call (a script that swallows them keeps counting). */
uint32_t script_vm_timeouts(void);

#ifdef __cplusplus
}
#endif
