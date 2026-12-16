#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "berry.h"
#include "script_vm.h"

static const script_host_t *s_host;
static bvm *s_vm;
static uint32_t s_budget_ms = 3000;
static uint32_t s_deadline;      /* absolute now_ms() value; 0 = no deadline armed */
static uint32_t s_timeouts;      /* heartbeats that raised during the current call */

void script_vm_set_host(const script_host_t *h) { s_host = h; }
const script_host_t *script_vm_host(void) { return s_host; }
void script_vm_set_budget(uint32_t ms) { s_budget_ms = ms ? ms : 3000; }
bool script_vm_is_open(void) { return s_vm != NULL; }

void script_vm_extend_deadline(uint32_t ms)
{
    if (s_deadline) {
        s_deadline += ms;
    }
}

/* ------------------------------------------------------------------ output -> host log */

static char s_line[160];
static size_t s_line_len;

static void flush_line(void)
{
    if (s_line_len) {
        s_line[s_line_len] = 0;
        if (s_host && s_host->log) {
            s_host->log(s_line);
        }
        s_line_len = 0;
    }
}

void script_vm_write(const char *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (buf[i] == '\n') {
            flush_line();
        } else if (s_line_len < sizeof(s_line) - 1) {
            s_line[s_line_len++] = buf[i];
        }
    }
}

/* ------------------------------------------------------------------ Berry port layer (replaces berry/default/be_port.c + be_modtab.c) */

BERRY_API void be_writebuffer(const char *buffer, size_t length) { script_vm_write(buffer, length); }
BERRY_API char *be_readstring(char *buffer, size_t size) { (void)buffer; (void)size; return NULL; }

/* No file access from scripts: every open fails, so `import x` of a non-native module reports "module not found". */
void *be_fopen(const char *filename, const char *modes) { (void)filename; (void)modes; return NULL; }
int be_fclose(void *hfile) { (void)hfile; return -1; }
size_t be_fwrite(void *hfile, const void *buffer, size_t length) { (void)hfile; (void)buffer; (void)length; return 0; }
size_t be_fread(void *hfile, void *buffer, size_t length) { (void)hfile; (void)buffer; (void)length; return 0; }
char *be_fgets(void *hfile, void *buffer, int size) { (void)hfile; (void)buffer; (void)size; return NULL; }
int be_fseek(void *hfile, long offset) { (void)hfile; (void)offset; return -1; }
long int be_ftell(void *hfile) { (void)hfile; return -1; }
long int be_fflush(void *hfile) { (void)hfile; return -1; }
size_t be_fsize(void *hfile) { (void)hfile; return 0; }

be_extern_native_module(string);
be_extern_native_module(json);
be_extern_native_module(math);
be_extern_native_module(time);
be_extern_native_module(global);
be_extern_native_module(gc);
be_extern_native_module(introspect);
be_extern_native_module(strict);
be_extern_native_module(undefined);

BERRY_LOCAL const bntvmodule *const be_module_table[] = {
    &be_native_module(string),
    &be_native_module(json),
    &be_native_module(math),
    &be_native_module(time),
    &be_native_module(global),
    &be_native_module(gc),
    &be_native_module(introspect),
    &be_native_module(strict),
    &be_native_module(undefined),
    &be_native_module_ld,
    &be_native_module_net,
    NULL
};

BERRY_LOCAL bclass_array be_class_table = { NULL };

/* ------------------------------------------------------------------ VM lifecycle + runaway guard */

/* Heartbeat (every ~16k VM instructions): abort scripts that exceed the wall-clock budget.
 * The exception is raised again on every later heartbeat, so a script that catches it with try/except
 * still cannot loop forever without the supervisor (script_task.c) noticing. */
static void obs_hook(bvm *vm, int event, ...)
{
    if (event == BE_OBS_VM_HEARTBEAT && s_deadline && s_host && (int32_t)(s_host->now_ms() - s_deadline) > 0) {
        s_timeouts++;
        be_raise(vm, "timeout_error", "script exceeded its time budget");
    }
}

uint32_t script_vm_timeouts(void) { return s_timeouts; }

/* Forget the VM without freeing it (used when the owning task was killed mid-execution: the heap state is unknown). */
void script_vm_abandon(void)
{
    s_vm = NULL;
    s_deadline = 0;
    s_line_len = 0;
}

void script_vm_close(void)
{
    if (s_vm) {
        be_vm_delete(s_vm);
        s_vm = NULL;
    }
    s_deadline = 0;
    flush_line();
}

bool script_vm_open(void)
{
    script_vm_close();
    s_vm = be_vm_new();
    if (!s_vm) {
        return false;
    }
    be_set_obs_hook(s_vm, obs_hook);
    /* Make the modules available as globals too, so `ld.label(...)` works without `import ld`. */
    static const char *const mods[] = { "ld", "net" };
    for (size_t i = 0; i < sizeof(mods) / sizeof(mods[0]); i++) {
        if (be_getmodule(s_vm, mods[i])) {
            be_setglobal(s_vm, mods[i]);
        }
        be_pop(s_vm, 1);
    }
    return true;
}

static void arm(void)
{
    s_timeouts = 0;
    s_deadline = s_host->now_ms() + s_budget_ms;
    if (!s_deadline) {
        s_deadline = 1;
    }
}

/* Failed be_loadbuffer / be_pcall leave (exception, message) on the stack. Capture, log, clean up. */
static void take_error(int top, char *err, size_t err_len)
{
    if (be_top(s_vm) - top >= 2) {
        const char *a = be_tostring(s_vm, -2);
        const char *b = be_tostring(s_vm, -1);
        if (err && err_len) {
            snprintf(err, err_len, "%s: %s", a ? a : "error", b ? b : "");
        }
        be_dumpexcept(s_vm); /* prints to the host log, including the traceback; pops 2 */
        flush_line();
    } else if (err && err_len) {
        snprintf(err, err_len, "error");
    }
    be_pop(s_vm, be_top(s_vm) - top);
}

int script_vm_run(const char *name, const char *src, size_t len, char *err, size_t err_len)
{
    if (!s_vm) {
        return -1;
    }
    int top = be_top(s_vm);
    arm();
    int r = be_loadbuffer(s_vm, name, src, len);
    if (r == 0) {
        r = be_pcall(s_vm, 0);
    }
    s_deadline = 0;
    if (r != 0) {
        take_error(top, err, err_len);
        return -1;
    }
    be_pop(s_vm, be_top(s_vm) - top);
    return 0;
}

bool script_vm_has(const char *fn)
{
    if (!s_vm) {
        return false;
    }
    int top = be_top(s_vm);
    bool ok = be_getglobal(s_vm, fn) && be_isfunction(s_vm, -1);
    be_pop(s_vm, be_top(s_vm) - top);
    return ok;
}

int script_vm_call(const char *fn, const script_arg_t *args, int nargs, char *err, size_t err_len)
{
    if (!s_vm) {
        return -1;
    }
    int top = be_top(s_vm);
    if (!(be_getglobal(s_vm, fn) && be_isfunction(s_vm, -1))) {
        be_pop(s_vm, be_top(s_vm) - top);
        return 1;
    }
    for (int i = 0; i < nargs; i++) {
        switch (args[i].t) {
        case SA_BOOL: be_pushbool(s_vm, args[i].v.b); break;
        case SA_INT:  be_pushint(s_vm, (bint)args[i].v.i); break;
        case SA_REAL: be_pushreal(s_vm, (breal)args[i].v.r); break;
        case SA_STR:  be_pushstring(s_vm, args[i].v.s ? args[i].v.s : ""); break;
        default:      be_pushnil(s_vm); break;
        }
    }
    arm();
    int r = be_pcall(s_vm, nargs);
    s_deadline = 0;
    if (r != 0) {
        take_error(top, err, err_len);
        return -1;
    }
    be_pop(s_vm, be_top(s_vm) - top);
    return 0;
}
