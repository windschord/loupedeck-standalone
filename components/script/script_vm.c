#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "berry.h"
#include "be_vm.h"      /* vm->gc.status: see vm_delete_quiet() */
#include "be_exec.h"    /* be_throw(): see stack_trap() */
#include "be_string.h"  /* str(), be_stack_base(): see script_vm_caller() */
#include "be_vector.h"
#include "script_alloc.h"
#include "script_vm.h"

static const script_host_t *s_host;
static bvm *s_vm;
static uint32_t s_budget_ms = 3000;
static char s_abort_src[24];     /* where the last SCRIPT_VM_ABORTED script was running */
static int s_abort_line;
static volatile uint32_t s_deadline;   /* absolute now_ms() value; 0 = no deadline armed (read by the supervisor) */
static uint32_t s_timeouts;      /* heartbeats that raised during the current call */
static jmp_buf s_abort_jmp;      /* the top-level protected call: hard stop lands here */
static volatile bool s_abort_armed;
static int s_reentry;            /* native -> Berry re-entry depth (ld.include) */
static volatile uint32_t s_deadline_pub;   /* copy of s_deadline readable from the supervisor timer */

#define MAX_DEFER 8
static void *s_defer[MAX_DEFER];

bool script_vm_defer_free(void *p)
{
    for (int i = 0; p && i < MAX_DEFER; i++) {
        if (!s_defer[i]) {
            s_defer[i] = p;
            return true;
        }
    }
    return false;
}

void script_vm_defer_release(void *p)
{
    for (int i = 0; p && i < MAX_DEFER; i++) {
        if (s_defer[i] == p) {
            s_defer[i] = NULL;
            break;
        }
    }
    free(p);
}

static void defer_flush(void)
{
    for (int i = 0; i < MAX_DEFER; i++) {
        free(s_defer[i]);
        s_defer[i] = NULL;
    }
}

void script_vm_set_host(const script_host_t *h) { s_host = h; }
const script_host_t *script_vm_host(void) { return s_host; }
/* REQ-0015: time budget for script handlers */
void script_vm_set_budget(uint32_t ms) { s_budget_ms = ms ? ms : 3000; }
bool script_vm_is_open(void) { return s_vm != NULL; }

void script_vm_extend_deadline(uint32_t ms)
{
    if (s_deadline) {
        s_deadline += ms;
    }
}

uint32_t script_vm_overrun_ms(void)
{
    uint32_t d = s_deadline;
    if (!d || !s_host) {
        return 0;
    }
    int32_t over = (int32_t)(s_host->now_ms() - d);
    return over > 0 ? (uint32_t)over : 0;
}

bool script_vm_reenter(void)
{
    if (s_reentry >= SCRIPT_MAX_REENTRY) {
        return false;
    }
    s_reentry++;
    return true;
}

void script_vm_reenter_done(void)
{
    if (s_reentry > 0) {
        s_reentry--;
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
be_extern_native_module(math);
be_extern_native_module(time);
be_extern_native_module(global);
be_extern_native_module(gc);
be_extern_native_module(introspect);
be_extern_native_module(strict);
be_extern_native_module(undefined);

BERRY_LOCAL const bntvmodule_t *const be_module_table[] = {
    &be_native_module(string),
    &be_native_module_json_front,
    &be_native_module(math),
    &be_native_module(time),
    &be_native_module(global),
    &be_native_module(gc),
    &be_native_module(introspect),
    &be_native_module(strict),
    &be_native_module(undefined),
    &be_native_module_ld,
    &be_native_module_net,
    &be_native_module_spotify,
    &be_native_module_json_stock,
    NULL
};

BERRY_LOCAL bclass_array be_class_table = { NULL };

/* ------------------------------------------------------------------ VM lifecycle + runaway guard */

/*
 * Cooperative stop, in two steps. The heartbeat (every ~16k VM instructions) runs between two VM instructions, never
 * inside a native function, so it is a safe place to stop.
 *  1. Past the budget it raises "timeout_error" in the running script, on EVERY heartbeat: a script that catches the
 *     exception with try/except and keeps looping is interrupted again and again.
 *  2. If the script still runs SCRIPT_VM_SOFT_GRACE_MS after the budget (i.e. it swallows the exception), the VM
 *     longjmps back to the top-level protected call and the VM is discarded (state lost, reload main.be). No task
 *     is ever killed, so no lock/heap can be orphaned.
 */
static void obs_hook(bvm *vm, int event, ...)
{
    if (event == BE_OBS_GC_START) {
        script_alloc_gc(1);
        return;
    }
    if (event == BE_OBS_GC_END) {
        script_alloc_gc(0);
        return;
    }
    if (event != BE_OBS_VM_HEARTBEAT || !s_deadline || !s_host) {
        return;
    }
    if (s_host->at) {
        char src[24];
        int line = script_vm_caller(src, sizeof(src));
        s_host->at(src, line);
    }
    int32_t over = (int32_t)(s_host->now_ms() - s_deadline);
    if (over <= 0) {
        return;
    }
    s_timeouts++;
    if (over > (int32_t)SCRIPT_VM_SOFT_GRACE_MS && s_abort_armed) {
        s_abort_armed = false;
        s_abort_line = script_vm_caller(s_abort_src, sizeof(s_abort_src));
        longjmp(s_abort_jmp, 1);
    }
    be_raise(vm, "timeout_error", "script exceeded its time budget");
}

uint32_t script_vm_timeouts(void) { return s_timeouts; }

int script_vm_abort_place(char *src, size_t len)
{
    snprintf(src, len, "%s", s_abort_src);
    return s_abort_line;
}

/* A native function does not push an ip, so vm->ip still is the one of the Berry function that called it (see
 * repair_stack() and sourceinfo() in be_debug.c). */
int script_vm_caller(char *src, size_t len)
{
    if (len) {
        src[0] = 0;
    }
    if (!s_vm || !s_vm->cf || !s_vm->ip) {
        return 0;
    }
    const bcallframe *base = be_stack_base(&s_vm->callstack);
    for (const bcallframe *cf = s_vm->cf; cf >= base; cf--) {
        if (!cf->func || !var_isclosure(cf->func)) {
            continue;
        }
        const bproto *p = ((bclosure *)var_toobj(cf->func))->proto;
        int pc = (int)(s_vm->ip - p->code) - 1;
        if (!p->lineinfo || pc < -1 || pc >= p->codesize) {
            return 0;
        }
        if (len && p->source) {
            snprintf(src, len, "%s", str(p->source));
        }
        int i = 0;
        while (i < p->nlineinfo - 1 && pc > (int)p->lineinfo[i].endpc) {
            i++;
        }
        return p->lineinfo[i].linenumber;
    }
    return 0;
}

/* Berry runs `deinit` destructors of every live instance while the VM is deleted. A script-defined deinit could
 * loop or raise (an exception with no handler aborts the firmware), so teardown must not run script code: setting
 * the GC "in alloc" flag (bit 2 of gc.status in the pinned Berry, GC_ALLOC in be_gc.c) makes destruct_object() a no-op. */
#define LD_BERRY_GC_ALLOC (1 << 2)
#define LD_BERRY_GC_HALT  (1 << 1)    /* GC_HALT: set while destructors run; an exception there leaves it set */

static void vm_delete_quiet(bvm *vm)
{
    vm->gc.status |= LD_BERRY_GC_ALLOC;
    be_vm_delete(vm);
    script_alloc_vm_deleted();
}

void script_vm_close(void)
{
    if (s_vm) {
        vm_delete_quiet(s_vm);
        s_vm = NULL;
    }
    defer_flush();
    s_deadline = 0;
    s_abort_armed = false;
    s_reentry = 0;
    flush_line();
}

/* The C stack is nearly used up (probe in be_assert, see berry_conf.h). Normally unwind like a failed allocation. In
 * the middle of a collection (deinit running there) that is not safe, so take the hard-stop path: longjmp to the
 * top-level protected call, which discards the VM. */
static void stack_trap(int in_gc)
{
    if (in_gc) {
        if (s_abort_armed) {
            s_abort_armed = false;
            s_abort_line = script_vm_caller(s_abort_src, sizeof(s_abort_src));
            longjmp(s_abort_jmp, 1);
        }
        return;
    }
    if (s_vm && s_vm->errjmp) {
        be_throw(s_vm, BE_MALLOC_FAIL);
    }
}

bool script_vm_open(void)
{
    script_vm_close();
    script_alloc_set_stack_trap(stack_trap);
    script_mods_init();
    s_vm = be_vm_new();
    if (!s_vm) {
        return false;
    }
    be_set_obs_hook(s_vm, obs_hook);
    /* Make the modules available as globals too, so `ld.label(...)` works without `import ld`. */
    static const char *const mods[] = { "ld", "net", "spotify" };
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
    script_alloc_gc(0);   /* a collection that raised midway never reached BE_OBS_GC_END */
    s_timeouts = 0;
    s_reentry = 0;
    uint32_t d = s_host->now_ms() + s_budget_ms;
    s_deadline = d ? d : 1;
}

/* Failed be_loadbuffer / be_pcall leave (exception, message) on the stack. Capture, log, clean up. */
static void take_error(int r, int top, char *err, size_t err_len)
{
    if (r == BE_MALLOC_FAIL) {
        /* no Berry exception object exists for this one (Berry cannot allocate one): synthesize the text */
        if (err && err_len) {
            snprintf(err, err_len, "memory_error: script heap limit reached");
        }
        script_vm_write("memory_error: script heap limit reached\n", 40);
    } else if (be_top(s_vm) - top >= 2 && be_isstring(s_vm, -2) && be_isstring(s_vm, -1)) {
        /* only string exceptions are converted: be_tostring() of any other value may run a user tostring(), and an
         * exception raised there has no handler any more (the protected call is over) and would abort() the firmware */
        const char *a = be_tostring(s_vm, -2);
        const char *b = be_tostring(s_vm, -1);
        if (err && err_len) {
            snprintf(err, err_len, "%s: %s", a ? a : "error", b ? b : "");
        }
        be_dumpexcept(s_vm); /* prints to the host log, including the traceback; pops 2 (it converts under its own pcall) */
        flush_line();
    } else if (be_top(s_vm) - top >= 2) {
        static const char MSG[] = "error: non-string exception (not converted to text)";
        if (err && err_len) {
            snprintf(err, err_len, "%s", MSG);
        }
        script_vm_write(MSG, sizeof(MSG) - 1);
        script_vm_write("\n", 1);
    } else if (err && err_len) {
        snprintf(err, err_len, "error");
    }
    be_pop(s_vm, be_top(s_vm) - top);
}

/* An exception that escapes a destructor (deinit running inside a normal collection) leaves the collector halted
 * and half-way through its sweep: it would never free anything again. Such a VM is discarded, like after a hard stop.
 * True if it was. */
static bool discard_if_gc_halted(void)
{
    if (s_vm && (s_vm->gc.status & LD_BERRY_GC_HALT)) {
        script_alloc_gc(0);   /* the interrupted collection never reached BE_OBS_GC_END */
        bvm *dead = s_vm;
        s_vm = NULL;
        s_deadline = 0;
        s_reentry = 0;
        vm_delete_quiet(dead);
        defer_flush();
        s_line_len = 0;
        return true;
    }
    return false;
}

/* Runs fn(ctx) with the hard-stop landing pad armed. Returns fn's result or SCRIPT_VM_ABORTED (VM already discarded). */
static int guarded(int (*fn)(void *), void *ctx)
{
    volatile int r;
    s_abort_src[0] = 0;
    s_abort_line = 0;
    s_abort_armed = true;
    if (setjmp(s_abort_jmp) == 0) {
        r = fn(ctx);
        s_abort_armed = false;
    } else {
        /* longjmp out of vm_exec: the C frames (and Berry's errjmp chain) are gone, the VM is not reusable. */
        s_abort_armed = false;
        script_alloc_gc(0);   /* the collection that was running never reached BE_OBS_GC_END */
        bvm *dead = s_vm;
        s_vm = NULL;
        s_deadline = 0;
        s_reentry = 0;
        if (dead) {
            vm_delete_quiet(dead);
        }
        defer_flush();   /* buffers whose owner frame was skipped by the longjmp */
        s_line_len = 0;
        r = SCRIPT_VM_ABORTED;
    }
    return r;
}

typedef struct { const char *name, *src; size_t len; int top; } run_ctx_t;

static int run_body(void *c)
{
    run_ctx_t *x = c;
    int r = be_loadbuffer(s_vm, x->name, x->src, x->len);
    if (r == 0) {
        r = be_pcall(s_vm, 0);
    }
    return r;
}

int script_vm_run(const char *name, const char *src, size_t len, char *err, size_t err_len)
{
    if (!s_vm) {
        return -1;
    }
    run_ctx_t x = { name, src, len, be_top(s_vm) };
    arm();
    int r = guarded(run_body, &x);
    if (r == SCRIPT_VM_ABORTED) {
        if (err && err_len) {
            snprintf(err, err_len, "timeout_error: script did not stop after its time budget; VM discarded");
        }
        return SCRIPT_VM_ABORTED;
    }
    s_deadline = 0;
    if (r != 0) {
        take_error(r, x.top, err, err_len);
        return discard_if_gc_halted() ? SCRIPT_VM_ABORTED : -1;
    }
    if (discard_if_gc_halted()) {   /* a destructor's exception was caught by the script itself: the GC stays halted */
        if (err && err_len) {
            snprintf(err, err_len, "gc_error: a destructor raised during a collection; VM discarded");
        }
        return SCRIPT_VM_ABORTED;
    }
    be_pop(s_vm, be_top(s_vm) - x.top);
    return 0;
}

/* Berry API calls that allocate (be_getglobal interns the name, be_pushstring copies) raise memory_error through
 * the active error handler, and abort() the whole firmware when there is none. Everything therefore runs inside
 * a protected call of a small native trampoline, so hitting the heap cap only fails this one call. */
static const char *s_t_fn;
static const script_arg_t *s_t_args;
static int s_t_nargs;
static int s_t_state;       /* 0 = called, 1 = function missing / not callable */

static int has_tramp(bvm *vm)
{
    s_t_state = (be_getglobal(vm, s_t_fn) && be_isfunction(vm, -1)) ? 0 : 1;
    be_return_nil(vm);
}

static int call_tramp(bvm *vm)
{
    be_stack_require(vm, s_t_nargs + 4 + BE_STACK_FREE_MIN);
    if (!(be_getglobal(vm, s_t_fn) && be_isfunction(vm, -1))) {
        s_t_state = 1;
        be_return_nil(vm);
    }
    for (int i = 0; i < s_t_nargs; i++) {
        const script_arg_t *a = &s_t_args[i];
        switch (a->t) {
        case SA_BOOL: be_pushbool(vm, a->v.b); break;
        case SA_INT:  be_pushint(vm, (bint)a->v.i); break;
        case SA_REAL: be_pushreal(vm, (breal)a->v.r); break;
        case SA_STR:  be_pushstring(vm, a->v.s ? a->v.s : ""); break;
        default:      be_pushnil(vm); break;
        }
    }
    be_call(vm, s_t_nargs);
    be_return_nil(vm);
}

static int tramp_body(void *c)
{
    be_pushntvfunction(s_vm, (bntvfunc)c);
    return be_pcall(s_vm, 0);
}

bool script_vm_has(const char *fn)
{
    if (!s_vm) {
        return false;
    }
    int top = be_top(s_vm);
    s_t_fn = fn;
    s_t_state = 1;
    arm();
    int r = guarded(tramp_body, (void *)has_tramp);
    if (r == SCRIPT_VM_ABORTED) {
        return false;
    }
    s_deadline = 0;
    be_pop(s_vm, be_top(s_vm) - top);
    if (discard_if_gc_halted()) {
        return false;
    }
    return r == 0 && s_t_state == 0;
}

int script_vm_call(const char *fn, const script_arg_t *args, int nargs, char *err, size_t err_len)
{
    if (!s_vm) {
        return -1;
    }
    int top = be_top(s_vm);
    s_t_fn = fn;
    s_t_args = args;
    s_t_nargs = nargs;
    s_t_state = 0;
    arm();
    int r = guarded(tramp_body, (void *)call_tramp);
    if (r == SCRIPT_VM_ABORTED) {
        if (err && err_len) {
            snprintf(err, err_len, "timeout_error: script did not stop after its time budget; VM discarded");
        }
        return SCRIPT_VM_ABORTED;
    }
    s_deadline = 0;
    if (r != 0) {
        take_error(r, top, err, err_len);
        return discard_if_gc_halted() ? SCRIPT_VM_ABORTED : -1;
    }
    if (discard_if_gc_halted()) {   /* a destructor's exception was caught by the script itself: the GC stays halted */
        if (err && err_len) {
            snprintf(err, err_len, "gc_error: a destructor raised during a collection; VM discarded");
        }
        return SCRIPT_VM_ABORTED;
    }
    be_pop(s_vm, be_top(s_vm) - top);
    return s_t_state == 1 ? 1 : 0;
}
