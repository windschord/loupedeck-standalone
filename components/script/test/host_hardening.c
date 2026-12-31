/*
 * Host-side hardening test: malicious / broken scripts against the real Berry VM + our ld/net modules, running on a
 * pthread whose stack has the firmware's size (CONFIG_LDP_SCRIPT_TASK_STACK = 32KB, override: HARDENING_STACK_KB),
 * with the same allocator (cap + stack guard) as the firmware. A crash (SIGSEGV on the guard page, ASan report,
 * abort()) fails the test; so does a stack high-water mark that leaves no safety margin.
 *
 * Covered (REVIEW.md, "Berry 悪性入力集"): include recursion, tostring recursion, deeply nested data (str/json.dump),
 * deep json.load input, memory growth until the heap cap, missing/mistyped arguments, timeouts that the script
 * swallows (spin2) with hard stop, destructors at VM teardown, the ld.include nesting limit, parser depth, long
 * script-action string arguments. Plus the pure helpers: capped allocator, log ring (device restart), safe mode.
 *
 * Why not script_task.c under a FreeRTOS POSIX port: the port needs the IDF FreeRTOS sources, the queue/event
 * plumbing and half of the firmware (config, actions, loupedeck, NVS, esp_timer) stubbed out; that costs more than
 * it proves. The stop logic that matters (budget -> timeout_error -> hard stop) lives in script_vm.c and is tested
 * here directly; script_task.c only reacts to SCRIPT_VM_ABORTED (reload / safe mode), which is plain control flow
 * and is covered by the firmware build plus the hardware checklist in the PR.
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "script_alloc.h"
#include "script_logbuf.h"
#include "script_safe.h"
#include "script_vm.h"

#define STACK_RESERVE 8192          /* same as SCRIPT_STACK_RESERVE in script_task.c */
#define HEAP_CAP      (320 * 1024)  /* smaller than the firmware default so growth tests finish fast */

static int g_fail;
static char g_log[8192];
static char g_calls[2048];
static const char *g_http_body = "{}";
static char *g_big_body;

static void expect(const char *what, int cond)
{
    if (!cond) {
        printf("FAIL: %s\n  calls: %s\n  log: %.600s\n", what, g_calls, g_log);
        g_fail++;
    } else {
        printf("ok:   %s\n", what);
    }
}

static void rec(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void rec(const char *fmt, ...)
{
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    strncat(g_calls, b, sizeof(g_calls) - strlen(g_calls) - 1);
    strncat(g_calls, ";", sizeof(g_calls) - strlen(g_calls) - 1);
}

/* ---- stubbed host */
static int h_label(int p, int k, const char *t) { rec("label(%d,%d,%s)", p, k, t); return 0; }
static int h_bg(int p, int k, uint8_t r, uint8_t g, uint8_t b) { rec("bg(%d,%d,%02x%02x%02x)", p, k, r, g, b); return 0; }
static int h_redraw(int k) { rec("redraw(%d)", k); return 0; }
static int h_btn(int id, uint8_t r, uint8_t g, uint8_t b) { rec("btn(%d,%02x%02x%02x)", id, r, g, b); return 0; }
static int h_vib(int p) { rec("vib(%d)", p); return 0; }
static int h_pidx(int i) { rec("page(%d)", i); return 0; }
static int h_pname(const char *n) { rec("page(%s)", n); return 0; }
static int h_bright(int l) { rec("bright(%d)", l); return 0; }
static void h_log(const char *l)
{
    strncat(g_log, l, sizeof(g_log) - strlen(g_log) - 1);
    strncat(g_log, "|", sizeof(g_log) - strlen(g_log) - 1);
}
/* every response body handed to the script layer is tracked; __wrap_free (link flag --wrap=free) sees it released */
static void *g_track[4096];
static int g_track_n, g_track_freed;
extern void __real_free(void *);
void __wrap_free(void *p)
{
    for (int i = 0; p && i < g_track_n; i++) {
        if (g_track[i] == p) {
            g_track[i] = NULL;
            g_track_freed++;
            break;
        }
    }
    __real_free(p);
}

static int h_http(const script_http_req_t *rq, script_http_res_t *rs)
{
    rec("http(%s,%s)", rq->method, rq->url);
    rs->status = 200;
    rs->body = strdup(g_big_body ? g_big_body : g_http_body);
    if (rs->body && g_track_n < 4096) {
        g_track[g_track_n++] = rs->body;
    }
    rs->len = strlen(rs->body);
    return 0;
}
static int h_mqtt(const char *t, const char *p, int q, bool r) { rec("mqtt(%s,%s,%d,%d)", t, p, q, r); return 0; }
static int h_wol(const char *m, const char *b) { rec("wol(%s,%s)", m, b ? b : "-"); return 0; }
static int h_read(const char *n, char **buf, size_t *len)
{
    const char *src = NULL;
    if (!strcmp(n, "self")) {
        src = "ld.include('self')\n";                       /* include recursion */
    } else if (!strcmp(n, "ping")) {
        src = "ld.include('pong')\n";                       /* mutual include recursion */
    } else if (!strcmp(n, "pong")) {
        src = "ld.include('ping')\n";
    } else if (!strcmp(n, "lvl1")) {
        src = "ld.include('lvl2')\nglobal_ok = 1\n";        /* legitimate nesting: 3 deep */
    } else if (!strcmp(n, "lvl2")) {
        src = "ld.include('lvl3')\n";
    } else if (!strcmp(n, "lvl3")) {
        src = "var x = 3\n";
    } else if (!strcmp(n, "spin")) {
        src = "while true try while true end except .. end end\n";   /* swallows timeouts, inside an include */
    } else {
        return -1;
    }
    *buf = strdup(src);
    *len = strlen(src);
    return 0;
}
static int h_key_state(int p, int k, int st, const char *text)
{
    rec("key_state(%d,%d,%d,%s)", p, k, st, text ? text : "<null>");
    return k >= 0 && k <= 14 ? 0 : -1;
}
static int h_knob_label(int p, int k, const script_knob_label_t *o)
{
    rec("knob_label(%d,%d,%s,fg=%s%02x%02x%02x,bg=%s%02x%02x%02x,icon=%s)", p, k, o->text ? o->text : "<null>",
        o->has_fg ? "" : "-", o->fg[0], o->fg[1], o->fg[2], o->has_bg ? "" : "-", o->bg[0], o->bg[1], o->bg[2],
        o->icon ? o->icon : "<null>");
    return k >= 1 && k <= 6 ? 0 : -1;
}
static int h_knob_value(int p, int k, double v, double lo, double hi)
{
    rec("knob_value(%d,%d,%g,%g,%g)", p, k, v, lo, hi);
    return k >= 1 && k <= 6 && hi > lo ? 0 : -1;
}
static void h_tick(int ms) { rec("tick(%d)", ms); }
static uint32_t h_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static char g_saved[256];
static int h_save(const char *n, const char *json) { (void)n; snprintf(g_saved, sizeof(g_saved), "%s", json ? json : ""); return 0; }
static int h_load(const char *n, char **json) { (void)n; *json = g_saved[0] ? strdup(g_saved) : NULL; return 0; }

static const script_host_t HOST = {
    h_label, h_bg, h_redraw, h_btn, h_vib, h_pidx, h_pname, h_bright, h_log, h_http, h_mqtt, h_wol, h_read, h_tick, h_now,
    NULL, h_save, h_load,
    NULL, NULL,   /* no Spotify host: the module must raise instead of crashing */
    h_knob_label, h_knob_value, h_key_state,
};

static void reset(void)
{
    g_calls[0] = 0;
    g_log[0] = 0;
}

static char g_err[256];

static int run(const char *src)
{
    reset();
    g_err[0] = 0;
    return script_vm_run("t.be", src, strlen(src), g_err, sizeof(g_err));
}

static int call0(const char *fn)
{
    reset();
    g_err[0] = 0;
    return script_vm_call(fn, NULL, 0, g_err, sizeof(g_err));
}

static int fresh(void)
{
    script_vm_close();
    return script_vm_open();
}

/* ---- the VM must still be usable after an attack */
static int vm_alive(void)
{
    reset();
    const char *s = "def alive() ld.log('alive') end\n";
    if (script_vm_run("alive.be", s, strlen(s), g_err, sizeof(g_err)) != 0) {
        printf("      (alive: run failed: %s)\n", g_err);
        return 0;
    }
    return script_vm_call("alive", NULL, 0, g_err, sizeof(g_err)) == 0 && strstr(g_log, "alive");
}

/* ------------------------------------------------------------------ tests running on the 32KB pthread */

static void test_include(void)
{
    printf("-- include recursion\n");
    fresh();
    int r = run("ld.include('self')\n");
    expect("self-include is refused (nesting cap), not a stack overflow", r == -1 && strstr(g_log, "nested too deeply"));
    expect("VM alive after include recursion", vm_alive());
    r = run("ld.include('ping')\n");
    expect("mutual include is refused", r == -1 && strstr(g_log, "nested too deeply"));
    fresh();
    r = run("import global\nld.include('lvl1')\nglobal.done = 1\n");
    expect("legitimate 3-level include still works", r == 0);
    r = run("ld.include('nope')\n");
    expect("missing include reports an error", r == -1 && strstr(g_err, "io_error"));
    expect("VM alive after a missing include", vm_alive());
}

static void test_tostring(void)
{
    printf("-- tostring / nested data recursion\n");
    fresh();
    size_t refused0 = script_alloc_stack_refusals();
    int r = run("class A def tostring() return str(self) end end\nprint(A())\n");
    expect("tostring -> str(self) recursion ends with an error", r == -1);
    printf("      (%s)\n", g_err);
    expect("VM alive after tostring recursion", vm_alive());

    r = run("class B def tostring() var s = 'b' + str(self) return s end end\nprint(B())\n");
    expect("tostring recursion with string building ends with an error", r == -1);
    expect("VM alive (2)", vm_alive());

    r = run("class C def tostring() return str(D()) end end\nclass D def tostring() return str(C()) end end\nprint(C())\n");
    expect("mutual tostring recursion ends with an error", r == -1);
    expect("VM alive (3)", vm_alive());

    r = run("def f() var l = []\nfor i: 0 .. 20000 l = [l] end\nprint(str(l)) end\nf()\n");
    expect("deeply nested list: str() ends cleanly (error or result), no crash", r == 0 || r == -1);
    expect("VM alive (4)", vm_alive());

    r = run("import json\ndef f() var l = []\nfor i: 0 .. 20000 l = [l] end\nprint(json.dump(l)) end\nf()\n");
    expect("deeply nested list: json.dump ends cleanly, no crash", r == 0 || r == -1);
    expect("VM alive (5)", vm_alive());

    r = run("def f() var a = []\nvar b = []\nfor i: 0 .. 20000 a = [a] b = [b] end\nprint(a == b) end\nf()\n");
    expect("deeply nested list: == ends cleanly, no crash", r == 0 || r == -1);
    expect("VM alive (6)", vm_alive());

    size_t cap = script_alloc_limit();
    script_alloc_set_limit(8u << 20);       /* room for the full Berry value stack (BE_STACK_TOTAL_MAX) */
    r = run("def f(n) return f(n + 1) + 1 end\nf(0)\n");
    script_alloc_set_limit(cap);
    expect("plain Berry recursion hits the Berry stack limit (heap, not C stack)", r == -1 && strstr(g_err, "stack overflow"));
    fresh();   /* the Berry value stack keeps its grown size: start over under the small test cap */
    expect("VM alive (7)", vm_alive());
    printf("      (allocations refused by the stack guard so far: %u)\n", (unsigned)(script_alloc_stack_refusals() - refused0));
}

/* C recursion that never allocates: the Berry value stack is grown first (by plain recursion, which is checked at the
 * allocator and is shallow in C), then deeply nested lists are built iteratively. `==`, `!=` and json.dump then
 * recurse in C with every allocation served from existing capacity, so only the probe in be_assert (berry_conf.h)
 * can stop them before the 32KB stack runs out. */
static void test_alloc_free_recursion(void)
{
    printf("-- C recursion without allocation (==, !=, json.dump on nested lists)\n");
    fresh();
    size_t cap = script_alloc_limit();
    script_alloc_set_limit(16u << 20);
    size_t refused0 = script_alloc_stack_refusals();
    const char *grow = "def grow(n) if n > 0 return grow(n - 1) + 1 end return 0 end\ngrow(600)\n";
    expect("value stack pre-grown", run(grow) == 0);
    static const char *const OPS[] = { "==", "!=" };
    for (int i = 0; i < 2; i++) {
        char prog[400];
        snprintf(prog, sizeof(prog),
                 "def f() var a = []\nvar b = []\nfor i: 0 .. 4000 a = [a] b = [b] end\nreturn a %s b end\nf()\n", OPS[i]);
        int r = run(prog);
        expect(i ? "deeply nested list != ends with an error, no crash" : "deeply nested list == ends with an error, no crash",
               r == -1 && strstr(g_err, "memory_error"));
        expect("VM alive after nested compare", vm_alive());
        run(grow);
    }
    expect("the C stack guard (not the heap cap) refused it", script_alloc_stack_refusals() > refused0);
    int r = run("def f() var a = [1, [2, [3]]]\nvar b = [1, [2, [3]]]\nld.log(str(a == b) + str(a != b)) end\nf()\n");
    expect("a shallow list compare still works", r == 0 && strstr(g_log, "truefalse"));

    r = run("import json\ndef f() var l = []\nfor i: 0 .. 4000 l = [l] end\nreturn json.dump(l) end\nf()\n");
    expect("json.dump of a 4000-deep list is refused", r == -1 && strstr(g_err, "nesting too deep"));
    expect("VM alive after json.dump of a deep list", vm_alive());
    r = run("import json\ndef f() var l = []\nvar m = {'k': l}\nm['k'] = m\nreturn json.dump(m) end\nf()\n");
    expect("json.dump of a self-referencing map is refused", r == -1 && strstr(g_err, "nesting too deep"));
    r = run("import json\ndef f() var l = [1]\nfor i: 0 .. 30 l = [l] end\nreturn json.dump(l) end\nld.log(f())\n");
    expect("json.dump of a 32-deep list works", r == 0 && strstr(g_log, "[[[[["));
    r = run("import json\nvar s=[1] for i:1..31 s=[s] end ld.save('s', s) print(json.dump(ld.load('s')))");
    expect("ld.save / ld.load of a 32-deep list work", r == 0 && strstr(g_log, "[[[[["));
    r = run("import json\ndef f() var l = [1]\nfor i: 0 .. 31 l = {'a': l} end\nreturn json.dump(l) end\nf()\n");
    expect("json.dump of a 33-deep structure is refused", r == -1 && strstr(g_err, "nesting too deep"));
    /* shared sub-lists: 28 levels of [x, x] have depth 29 but 2^28 root-to-leaf paths; refused by the work budget, fast */
    uint32_t t0 = h_now();
    r = run("import json\ndef f() var l = [1]\nfor i: 0 .. 27 l = [l, l] end\nreturn json.dump(l) end\nf()\n");
    expect("json.dump of an exponentially shared structure is refused (work budget)", r == -1 && strstr(g_err, "too large"));
    expect("... without walking all its paths", h_now() - t0 < 1000);
    r = run("import json\ndef f() var l = []\nfor i: 0 .. 9000 l.push(i) end\nreturn json.dump(l) end\nf()\n");
    expect("json.dump of a 9000-element list is refused (work budget)", r == -1 && strstr(g_err, "too large"));
    r = run("import json\ndef f() var l = []\nfor i: 0 .. 3000 l.push(i) end\nreturn size(json.dump(l)) end\nld.log(str(f()))\n");
    expect("json.dump of a 3000-element list still works", r == 0);
    /* user tostring() must not run during the dump (it could grow the already-checked structure past the depth cap) */
    r = run("import json\nvar grew = false\nclass T def tostring() grew = true return 'x' end end\n"
            "def f() return json.dump([1, T()]) end\nf()\n");
    expect("json.dump refuses an instance (its tostring would run user code mid-dump)",
           r == -1 && strstr(g_err, "only lists, maps and scalars"));
    r = run("import json\nclass T def tostring() return 'x' end end\ndef f() return json.dump({T(): 1}) end\nf()\n");
    expect("... also as a map key", r == -1 && strstr(g_err, "only lists, maps and scalars"));
    r = run("import json\nclass T def tostring() return 'x' end end\ndef f() return json.dump({'k': {'j': [T()]}}) end\nf()\n");
    expect("... also deep inside", r == -1 && strstr(g_err, "only lists, maps and scalars"));
    /* 2nd argument: json.dump() would be_tostring() it after the check; an instance's tostring() could deepen the list */
    r = run("import json\nvar l = [1]\nclass T def tostring() var d = [] for i: 0 .. 100 d = [d] end l.push(d) return 'x' end end\n"
            "def f() return json.dump(l, T()) end\nf()\n");
    expect("json.dump refuses an instance as 2nd argument (its tostring would mutate the checked list)",
           r == -1 && strstr(g_err, "format argument"));
    r = run("import json\nvar l = [1]\nvar ran = false\nclass T def tostring() ran = true return 'x' end end\n"
            "def f() json.dump(l, T()) end\ntry f() except .. end\nld.log(ran ? 'RAN' : 'NOTRUN')\n");
    expect("... and that tostring() never ran", r == 0 && strstr(g_log, "NOTRUN"));
    r = run("import json\nld.log(json.dump([1], 3))\nld.log(json.dump([2], true))\nld.log(json.dump([3], nil))\nld.log(json.dump([4], 'format'))\n");
    expect("nil / bool / number / string 2nd arguments are accepted", r == 0 && strstr(g_log, "[3]") && strstr(g_log, "4"));
    expect("VM alive after the dump refusals", vm_alive());
    r = run("import json\nld.log(json.dump({'a': [1, 2, {'b': nil}], 'c': 'x'}))\nld.log(json.dump([1,2], 'format'))\n");
    expect("json.dump of normal data is unchanged", r == 0 && strstr(g_log, "\"a\":[1,2,{\"b\":null}]"));
    script_alloc_set_limit(cap);
    fresh();
    expect("VM alive after the recursion tests", vm_alive());
}

/* A destructor that runs into the time budget while a normal collection is destroying garbage: the exception leaves
 * the collector halted (GC_HALT) and half-way through its sweep, so the VM must not be kept. */
static void test_gc_halt(void)
{
    printf("-- exception out of a destructor during a collection\n");
    fresh();
    /* (an explicit gc.collect(): an exception out of an *automatic* collection inside be_newgcobj() would orphan the
     * object being created, a leak in upstream Berry that is independent of this test) */
    int r = run("import gc\nclass D def deinit() while true end end end\ndef f() for i: 0 .. 10 var d = D() end end\nf()\ngc.collect()\n");
    expect("timeout inside deinit during GC: the VM is discarded (not kept with a halted GC)", r == SCRIPT_VM_ABORTED && !script_vm_is_open());
    expect("calls on the discarded VM fail cleanly", call0("f") == -1);
    fresh();
    expect("a fresh VM works afterwards", vm_alive());
}

/* The same exception, but caught by the script itself (try/except around the collection): the protected call returns
 * normally with the collector still halted. That VM must be discarded too, otherwise nothing is ever freed again. */
static void test_gc_halt_caught(void)
{
    printf("-- exception out of a destructor, caught by the script\n");
    fresh();
    int r = run("import gc\nclass D def deinit() raise 'boom', 'in deinit' end end\n"
                "def f() for i: 0 .. 10 var d = D() end end\n"
                "def outer() try f() gc.collect() except .. ld.log('caught') end end\nouter()\n");
    expect("run: an exception from deinit caught by the script still discards the VM",
           r == SCRIPT_VM_ABORTED && !script_vm_is_open() && strstr(g_err, "gc_error"));
    fresh();
    r = run("import gc\nclass D def deinit() raise 'boom', 'in deinit' end end\n"
            "def f() for i: 0 .. 10 var d = D() end end\n"
            "def outer() try f() gc.collect() except .. ld.log('caught') end end\n");
    expect("definitions load fine", r == 0);
    r = call0("outer");
    expect("call: same, VM discarded and SCRIPT_VM_ABORTED returned", r == SCRIPT_VM_ABORTED && !script_vm_is_open());
    expect("calls on the discarded VM fail cleanly", call0("outer") == -1);
    fresh();
    expect("a fresh VM works afterwards (collector not halted)", vm_alive());
}

/* An exception that is not a string must not be converted to text (user tostring() with no handler left = abort()). */
static void test_error_report_safe(void)
{
    printf("-- error reporting of non-string exceptions\n");
    fresh();
    int r = run("class E def tostring() raise 'inner', 'from tostring' end end\nraise E(), E()\n");
    expect("raising an object whose tostring raises is reported, not fatal", r == -1 && strstr(g_err, "non-string exception"));
    expect("VM alive after it", vm_alive());
    r = run("class F def tostring() while true end end end\nraise F(), 'x'\n");
    expect("a tostring that loops is never run while reporting", r == -1 && strstr(g_err, "non-string exception"));
    r = run("raise 'my_error', 'plain text'\n");
    expect("string exceptions are reported as before", r == -1 && !strcmp(g_err, "my_error: plain text"));
    expect("VM alive (2)", vm_alive());
}

/* net.http: the response body is a plain malloc block; copying it into the Berry heap fails on a full heap and raises
 * non-locally. The block must still be freed (ASan's leak check is the judge in the sanitizer pass). */
static void test_http_full_heap(void)
{
    printf("-- net.http result conversion on a full heap\n");
    fresh();
    g_big_body = malloc(SCRIPT_HTTP_MAX_BODY + 1);
    memset(g_big_body, 'x', SCRIPT_HTTP_MAX_BODY);
    g_big_body[SCRIPT_HTTP_MAX_BODY] = 0;
    size_t cap = script_alloc_limit();
    int track0 = g_track_n, freed0 = g_track_freed;
    script_alloc_set_limit(script_alloc_used() + 12000);
    int r = run("var r = net.http('GET', 'http://h/')\nld.log(str(size(r['body'])))\n");
    script_alloc_set_limit(cap);
    expect("a 16KB body that does not fit the Berry heap raises memory_error", r == -1 && strstr(g_err, "memory_error"));
    /* (LSan does not report a block that is still reachable from a global, so count the release explicitly) */
    expect("... and its body was tracked and released exactly once", g_track_n - track0 == 1 && g_track_freed - freed0 == 1);
    free(g_big_body);
    g_big_body = NULL;
    fresh();
    r = run("var r = net.http('GET', 'http://h/')\nld.log(str(r['status']) + r['body'])\n");
    expect("the normal path still returns the response", r == 0 && strstr(g_log, "200{}"));
}

/* A destructor run by the collector compares two pre-built deep lists: the stack probe fires inside the GC, where an
 * exception cannot be unwound, so the VM must be stopped hard and discarded (no overflow, no halted GC kept). */
static void test_gc_deep_compare(void)
{
    printf("-- deep compare inside a destructor run by the collector\n");
    fresh();
    size_t cap = script_alloc_limit();
    script_alloc_set_limit(16u << 20);
    size_t refused0 = script_alloc_stack_refusals();
    expect("value stack pre-grown", run("def grow(n) if n > 0 return grow(n - 1) + 1 end return 0 end\ngrow(600)\n") == 0);
    int r = run("import gc\nimport global\nglobal.A = []\nglobal.B = []\n"
                "def build() for i: 0 .. 4000 global.A = [global.A] global.B = [global.B] end end\nbuild()\n"
                "class D def deinit() var x = (global.A == global.B) end end\n"
                "def mk() for i: 0 .. 3 var d = D() end end\nmk()\ngc.collect()\n");
    script_alloc_set_limit(cap);
    expect("deep compare in deinit during GC: VM discarded, no stack overflow", r == SCRIPT_VM_ABORTED && !script_vm_is_open());
    expect("the stack guard fired", script_alloc_stack_refusals() > refused0);
    fresh();
    expect("a fresh VM works afterwards", vm_alive());
}

/* An automatic collection runs a deinit while net.http converts its result; the deinit overflows the stack guard, which
 * hard-stops the VM (longjmp past be_pcall). The malloc'd response body must still be freed (ASan leak check). */
static void test_http_gc_abort(void)
{
    printf("-- net.http result conversion interrupted by a hard stop in a collection\n");
    fresh();
    script_vm_close();
    script_vm_open();
    int track0 = g_track_n, freed0 = g_track_freed;
    size_t cap = script_alloc_limit();
    script_alloc_set_limit(32u << 20);
    expect("value stack pre-grown", run("def grow(n) if n > 0 return grow(n - 1) + 1 end return 0 end\ngrow(600)\n") == 0);
    g_big_body = malloc(SCRIPT_HTTP_MAX_BODY + 1);
    memset(g_big_body, 'y', SCRIPT_HTTP_MAX_BODY);
    g_big_body[SCRIPT_HTTP_MAX_BODY] = 0;
    int r = run("import global\nglobal.A = []\nglobal.B = []\n"
                "def build() for i: 0 .. 4000 global.A = [global.A] global.B = [global.B] end end\nbuild()\n"
                "class D def deinit() var x = (global.A == global.B) end end\n"
                "def mk() for i: 0 .. 3 var d = D() end end\nmk()\n"
                "def loop() for i: 0 .. 2000 var r = net.http('GET', 'http://h/') end end\nloop()\n");
    script_alloc_set_limit(cap);
    free(g_big_body);
    g_big_body = NULL;
    expect("the hard stop happened inside net.http's conversion (VM discarded)", r == SCRIPT_VM_ABORTED && !script_vm_is_open());
    expect("every response body was released, including the one whose conversion was interrupted",
           g_track_n - track0 > 0 && g_track_n - track0 == g_track_freed - freed0);
    /* An abort that escapes an automatic collection inside be_newgcobj() orphans the object being created (upstream
     * Berry): a few bytes of Berry heap that nothing can free. Reclaim exactly those here (host allocator keeps a list
     * of live blocks), so the sanitizer sees no suppression at all and any other leak is still reported. */
    script_vm_close();
    size_t largest = 0;
    size_t live = script_alloc_host_live(&largest);
    printf("      (blocks left after the VM was deleted: %zu, largest %zu bytes; still counted as used: %zu)\n",
           live, largest, script_alloc_orphaned());
    expect("exactly one block survived the VM (the object under construction), no other leak", live == 1);
    expect("... and it is at most a 16KB string (not some other, bigger allocation)", largest <= SCRIPT_HTTP_MAX_BODY + 1024);
    expect("its bytes stay on the usage counter (they are really still allocated, issue #30) and are reported as orphaned",
           script_alloc_used() == script_alloc_orphaned() && script_alloc_orphaned() > largest && script_alloc_orphaned() <= largest + 64);
    size_t reported = script_alloc_orphaned();
    {   /* the limit keeps counting the orphan: a fresh VM has that much less room */
        size_t lim = script_alloc_limit();
        script_alloc_set_limit(reported + 1);   /* fits() refuses anything beyond the orphan itself */
        void *p = ld_be_malloc(64);
        expect("the orphan still counts against the limit (allocation refused)", p == NULL);
        script_alloc_set_limit(lim);
    }
    size_t orphaned = script_alloc_host_reclaim();
    expect("host reclaim frees exactly the orphaned bytes", orphaned == reported);
    expect("... and only then they leave the usage counter", script_alloc_used() == 0 && script_alloc_orphaned() == 0);
    fresh();
    expect("a fresh VM works afterwards", vm_alive());
}

/* The deferred-free slot is cleared on the normal path: a later hard stop / close must not free the buffer again
 * (a double free would be an ASan error; the wrapped free() also counts each tracked body exactly once). */
static void test_defer_no_double_free(void)
{
    printf("-- deferred buffers are freed exactly once\n");
    fresh();
    int track0 = g_track_n, freed0 = g_track_freed;
    int r = run("var r = net.http('GET', 'http://h/')\nld.log(str(r['status']))\n");
    expect("net.http completes normally", r == 0);
    expect("its body is already freed on the normal path", g_track_n - track0 == 1 && g_track_freed - freed0 == 1);
    r = run("def spin2() while true try while true end except .. end end end\nspin2()\n");
    expect("then a hard stop discards the VM", r == SCRIPT_VM_ABORTED);
    fresh();
    script_vm_close();
    expect("hard stop and close did not free the body again", g_track_freed - freed0 == 1);
    fresh();
    expect("VM alive", vm_alive());
}

static char *nested(char open, char close, int depth)
{
    size_t n = (size_t)depth * 2 + 4;
    char *b = malloc(n);
    memset(b, open, (size_t)depth);
    b[depth] = '1';
    memset(b + depth + 1, close, (size_t)depth);
    b[depth * 2 + 1] = 0;
    return b;
}

static void test_json(void)
{
    printf("-- json\n");
    fresh();
    const char *prog = "import json\nvar r = net.http('GET', 'http://h/')\nvar v = json.load(r['body'])\nld.log('loaded ' + str(v != nil))\n";
    for (int i = 0; i < 2; i++) {
        int depth = i ? 100000 : 45;       /* 45 levels overflowed the Berry stack in v1.1.0; 100000 overflows the C stack */
        g_big_body = nested('[', ']', depth);
        int r = run(prog);
        expect(i ? "json.load of a 100000-deep array is refused" : "json.load of a 45-deep array is refused",
               r == -1 && strstr(g_err, "nesting too deep"));
        free(g_big_body);
        g_big_body = NULL;
        expect("VM alive after deep json", vm_alive());
    }
    g_http_body = "{\"a\": [1, 2, {\"b\": \"[[[[\"}], \"c\": \"\\\"[\"}";
    int r = run(prog);
    expect("normal json (brackets inside strings are not nesting) loads", r == 0 && strstr(g_log, "loaded true"));
    g_http_body = "{}";
    r = run("import json\nld.log(json.dump({'k': [1, 2, 3]}))\nld.log(str(json.load('[1,[2,[3]]]')))\n");
    expect("json.dump / json.load through the front module", r == 0 && strstr(g_log, "{\"k\":[1,2,3]}") && strstr(g_log, "[1, [2, [3]]]"));
    r = run("import json\njson.load()\n");
    expect("json.load() without argument raises type_error", r == -1 && strstr(g_err, "type_error"));
    char *d32 = nested('[', ']', 32), *d33 = nested('[', ']', 33);
    expect("script_json_depth: 32 levels pass, 33 are over the limit",
           script_json_depth(d32, SCRIPT_JSON_MAX_DEPTH) == 32 && script_json_depth(d33, SCRIPT_JSON_MAX_DEPTH) > SCRIPT_JSON_MAX_DEPTH);
    g_big_body = d32;
    expect("a document nested exactly 32 deep loads", run(prog) == 0);
    g_big_body = d33;
    expect("a document nested 33 deep is refused", run(prog) == -1 && strstr(g_err, "nesting too deep"));
    g_big_body = NULL;
    free(d32);
    free(d33);
    expect("VM alive after json tests", vm_alive());
}

/* REQ-0015: VM heap cap */
static void test_memory(void)
{
    printf("-- memory cap\n");
    script_vm_close();
    size_t base = script_alloc_used();
    fresh();
    size_t fail0 = script_alloc_failures();
    int r = run("def f() var l = []\nwhile true l.push([1, 2, 3, 4, 5, 6, 7, 8]) end end\nf()\n");
    expect("list growth ends with memory_error at the cap", r == -1 && strstr(g_err, "memory"));
    printf("      (%s; used %u of %u)\n", g_err, (unsigned)script_alloc_used(), (unsigned)script_alloc_limit());
    expect("allocator stayed under the cap", script_alloc_used() <= script_alloc_limit());
    expect("allocator refused something", script_alloc_failures() > fail0);
    expect("VM alive after memory_error (garbage is collectable again)", vm_alive());

    r = run("def f() var s = 'x'\nwhile true s = s + s end end\nf()\n");
    expect("string doubling ends with memory_error", r == -1 && strstr(g_err, "memory"));
    expect("VM alive after string doubling", vm_alive());

    r = run("def f() var m = {}\nvar i = 0\nwhile true m[i] = 'v' + str(i) i += 1 end end\nf()\n");
    expect("map growth ends with an error", r == -1);
    expect("VM alive after map growth", vm_alive());

    script_vm_close();
    expect("closing the VM returns the whole heap (no leak, counter back to the start)", script_alloc_used() == base);
    fresh();
}

static const struct { const char *src, *kind; } BAD_ARGS[] = {
    { "ld.label()", "type_error" },
    { "ld.label(3)", "type_error" },
    { "ld.label('a', 'b')", "type_error" },
    { "ld.label(3, [1])", "type_error" },
    { "ld.label(3, 'x', 'p')", "type_error" },
    { "ld.label(3, 'x', 1, 2)", "type_error" },
    { "ld.label(99999999999, 'x')", "value_error" },
    { "ld.key_state(1)", "type_error" },
    { "ld.key_state('a', true)", "type_error" },
    { "ld.key_state(1, 1)", "type_error" },
    { "ld.key_state(1, true, 5)", "type_error" },
    { "ld.key_state(1, true, '1234567890123456')", "value_error" },
    { "ld.key_state(1, true, 'x', 'a')", "type_error" },
    { "ld.key_state(1, true, 'x', 0, 0)", "type_error" },
    { "ld.knob_label()", "type_error" },
    { "ld.knob_label(1)", "type_error" },
    { "ld.knob_label('a', 'b')", "type_error" },
    { "ld.knob_label(1, [1])", "type_error" },
    { "ld.knob_label(1, 'x', 5)", "type_error" },
    { "ld.knob_label(1, 'x', {}, 4)", "type_error" },
    { "ld.knob_label(1, 'x', {'fg': 'red'})", "value_error" },
    { "ld.knob_label(1, 'x', {'bg': 5})", "value_error" },
    { "ld.knob_label(1, 'x', {'icon': 5})", "type_error" },
    { "ld.knob_label(1, 'x', {'page': 'a'})", "type_error" },
    { "ld.knob_label(1, 'x', {'bogus': 1})", "value_error" },
    { "ld.knob_label(1, 'x', {7: 1})", "type_error" },
    { "ld.knob_label(99999999999, 'x')", "value_error" },
    { "ld.knob_value()", "type_error" },
    { "ld.knob_value(1, 2, 3)", "type_error" },
    { "ld.knob_value(1, 'a', 0, 1)", "type_error" },
    { "ld.knob_value(1, 2, nil, 1)", "type_error" },
    { "ld.knob_value(1, 2, 0, 1, 'p')", "type_error" },
    { "ld.knob_value(1, 2, 0, 1, 2, 3)", "type_error" },
    { "ld.knob_value(99999999999, 2, 0, 1)", "value_error" },
    { "import math\nld.knob_value(1, math.nan, 0, 1)", "value_error" },
    { "ld.bg()", "type_error" },
    { "ld.bg(1)", "type_error" },
    { "ld.bg(1, 2)", "type_error" },
    { "ld.bg(1, 'red')", "value_error" },
    { "ld.bg(1, '#ff0000', 'p')", "type_error" },
    { "ld.redraw('x')", "type_error" },
    { "ld.redraw(1, 2)", "type_error" },
    { "ld.button_color()", "type_error" },
    { "ld.button_color(1)", "type_error" },
    { "ld.button_color('a', '#ff0000')", "type_error" },
    { "ld.button_color(1, 'x')", "value_error" },
    { "ld.vibrate()", "type_error" },
    { "ld.vibrate('x')", "type_error" },
    { "ld.page()", "type_error" },
    { "ld.page(nil)", "type_error" },
    { "ld.page([])", "type_error" },
    { "ld.brightness()", "type_error" },
    { "ld.brightness('x')", "type_error" },
    { "ld.log()", "type_error" },
    { "ld.tick()", "type_error" },
    { "ld.tick('x')", "type_error" },
    { "ld.millis(1)", "type_error" },
    { "ld.include()", "type_error" },
    { "ld.save()", "type_error" },
    { "ld.save('a')", "type_error" },
    { "ld.save('a b', 1)", "value_error" },
    { "ld.save('a', ld.save)", "type_error" },
    { "ld.load()", "type_error" },
    { "ld.load(1)", "type_error" },
    { "ld.load('a', 1, 2)", "type_error" },
    { "ld.include(1)", "type_error" },
    { "net.http()", "type_error" },
    { "net.http('GET')", "type_error" },
    { "net.http(1, 2)", "type_error" },
    { "net.http('GET', 'http://h', 5)", "type_error" },
    { "net.http('GET', 'http://h', nil, 5)", "type_error" },
    { "net.http('GET', 'http://h', nil, {}, 'x')", "type_error" },
    { "net.mqtt()", "type_error" },
    { "net.mqtt('t')", "type_error" },
    { "net.mqtt(1, 'x')", "type_error" },
    { "net.mqtt('t', 'p', 'q')", "type_error" },
    { "net.mqtt('t', 'p', 1, 'yes')", "type_error" },
    { "net.mqtt('t', 'p', 7)", "value_error" },
    { "net.wol()", "type_error" },
    { "net.wol(5)", "type_error" },
    { "net.wol('aa:bb:cc:dd:ee:ff', 5)", "type_error" },
    { "spotify.now_playing(1)", "type_error" },
    { "spotify.now_playing()", "runtime_error" },   /* HOST has no Spotify support */
    { "spotify.cmd()", "type_error" },
    { "spotify.cmd(1)", "type_error" },
    { "spotify.cmd('next', [1])", "type_error" },
    { "spotify.cmd('next', 1, 2)", "type_error" },
    { "spotify.cmd('volume_set', 0.0)", "type_error" },   /* a real is no integer argument */
    { "spotify.cmd('next')", "runtime_error" },
    { "spotify.error(1)", "type_error" },
};

static void test_args(void)
{
    printf("-- argument validation\n");
    fresh();
    int bad = 0;
    for (size_t i = 0; i < sizeof(BAD_ARGS) / sizeof(BAD_ARGS[0]); i++) {
        /* a stale stack slot must never reach the host: run each case after a call that leaves other values behind */
        char prog[200];
        snprintf(prog, sizeof(prog), "ld.vibrate(1)\nld.page('vibrate')\n%s\n", BAD_ARGS[i].src);
        int r = run(prog);
        int ok = r == -1 && strstr(g_err, BAD_ARGS[i].kind);
        /* only the two setup calls may have reached the host */
        ok = ok && strstr(g_calls, "vib(1);page(vibrate);") == g_calls && strlen(g_calls) == strlen("vib(1);page(vibrate);");
        if (!ok) {
            printf("FAIL: '%s' -> r=%d err='%s' calls='%s'\n", BAD_ARGS[i].src, r, g_err, g_calls);
            bad++;
        }
    }
    expect("every malformed ld/net call raises the right error and never reaches the host", bad == 0);
    int r = run("ld.label(3, nil)\nld.label(3, 7)\nld.label(3, true)\nld.bg(1, '#ff0000', 2)\nld.redraw()\nld.redraw(4)\n"
                "net.mqtt('t', nil)\nnet.wol('aa:bb:cc:dd:ee:ff')\nnet.http('GET', 'http://h', nil, nil, nil)\n");
    expect("well-formed optional/nil arguments are still accepted", r == 0);
    r = run("var r = net.http('GET', 'http://h', 'b', {'X': 'y', 'Z': 1}, 500)\nld.log(str(r['status']))\n");
    expect("net.http with headers (non-string header values ignored)", r == 0 && strstr(g_log, "200"));
    expect("VM alive after argument errors", vm_alive());
}

/* REQ-0015: budget overrun and forced stop */
static void test_swallowed_timeout(void)
{
    printf("-- swallowed timeouts (spin2)\n");
    script_vm_set_budget(200);
    script_vm_close();
    size_t base = script_alloc_used();
    fresh();
    const char *spin = "def spin() while true end end\n"
                       "def spin2() while true try while true end except .. end end end\n"
                       "def polite() try while true end except 'timeout_error' ld.log('caught') end end\n";
    run(spin);

    uint32_t t0 = h_now();
    int r = call0("spin");
    uint32_t dt = h_now() - t0;
    expect("plain infinite loop: soft stop (timeout_error), VM kept", r == -1 && strstr(g_err, "timeout_error") && script_vm_is_open());
    printf("      (%u ms)\n", dt);
    expect("soft stop is prompt", dt < 1500);

    expect("script that catches the timeout once and returns is not killed", call0("polite") == 0 && strstr(g_log, "caught")
           && script_vm_is_open());

    t0 = h_now();
    r = call0("spin2");
    dt = h_now() - t0;
    expect("spin2 (swallows every timeout) is stopped hard", r == SCRIPT_VM_ABORTED);
    char at[24];
    int line = script_vm_abort_place(at, sizeof(at));       /* REQ-0030: the crash record names it */
    expect("the place of the hard stop is known", line >= 1 && at[0] != 0);
    printf("      (%u ms, %s)\n", dt, g_err);
    expect("hard stop within budget + grace", dt < 200 + SCRIPT_VM_SOFT_GRACE_MS + 1500);
    expect("hard stop discards the VM", !script_vm_is_open());
    expect("calls on the discarded VM fail cleanly", call0("spin") == -1 && !script_vm_has("spin"));
    expect("hard stop freed the whole heap", script_alloc_used() == base);
    expect("a fresh VM works afterwards", fresh() && vm_alive());

    /* the same inside a native -> Berry re-entry (ld.include) and inside tostring, i.e. longjmp across C frames */
    r = run("ld.include('spin')\n");
    expect("spin2 inside ld.include is stopped hard", r == SCRIPT_VM_ABORTED && !script_vm_is_open());
    fresh();
    r = run("class S def tostring() while true try while true end except .. end end end end\nprint(S())\n");
    expect("spin2 inside tostring() is stopped hard", r == SCRIPT_VM_ABORTED && !script_vm_is_open());
    expect("heap fully released after both", script_alloc_used() == base);
    fresh();
    r = run("def spin2() while true try while true end except .. end end end\nspin2()\n");
    expect("spin2 while loading the script (run) is stopped hard", r == SCRIPT_VM_ABORTED);
    expect("handler lookup after a lost VM does not crash", !script_vm_has("on_tick"));
    fresh();

    /* net.http time does not count: extend_deadline */
    script_vm_set_budget(300);
    expect("budget restored", fresh() && vm_alive());
}

static void test_teardown(void)
{
    printf("-- VM teardown must not run script code\n");
    fresh();
    int r = run("class D def deinit() while true end end end\nvar d = D()\n");
    expect("loop-in-deinit object created", r == 0);
    uint32_t t0 = h_now();
    script_vm_close();
    expect("closing a VM with a looping deinit returns immediately", h_now() - t0 < 500);
    fresh();
    r = run("class E def deinit() raise 'boom', 'in deinit' end end\nvar e = E()\n");
    expect("raising-deinit object created", r == 0);
    script_vm_close();   /* an unprotected raise would abort() the process */
    expect("closing a VM with a raising deinit does not abort", 1);
    fresh();
}

static void test_parser_depth(void)
{
    printf("-- compiler depth\n");
    fresh();
    for (int i = 0; i < 2; i++) {
        size_t n = 20000;
        char *src = malloc(n * 12 + 64);
        char *p = src;
        if (i == 0) {
            p += sprintf(p, "var x = ");
            for (size_t k = 0; k < n; k++) *p++ = '(';
            *p++ = '1';
            for (size_t k = 0; k < n; k++) *p++ = ')';
        } else {
            for (size_t k = 0; k < n; k++) p += sprintf(p, "if true ");
            for (size_t k = 0; k < n; k++) p += sprintf(p, "end ");
        }
        *p = 0;
        int r = script_vm_run("deep.be", src, (size_t)(p - src), g_err, sizeof(g_err));
        expect(i ? "20000 nested if-blocks: syntax error, no crash" : "20000 nested parentheses: syntax error, no crash", r == -1);
        free(src);
        expect("VM alive after compile bomb", vm_alive());
    }
}

static void test_long_args(void)
{
    printf("-- long call arguments\n");
    fresh();
    run("def fn_len(s, j) ld.log(str(size(s)) + ':' + str(size(j))) end\n");
    size_t n = 5000;
    char *big = malloc(n + 1);
    memset(big, 'a', n);
    big[n] = 0;
    script_arg_t a[2] = { { SA_STR, { .s = big } }, { SA_STR, { .s = "{\"x\":[1,2,3]}" } } };
    reset();
    int r = script_vm_call("fn_len", a, 2, g_err, sizeof(g_err));
    expect("a 5000-byte string argument arrives complete (no 63-byte truncation)", r == 0 && strstr(g_log, "5000:13"));
    free(big);

    script_arg_t many[8];
    for (int i = 0; i < 8; i++) {
        many[i].t = SA_INT;
        many[i].v.i = i;
    }
    run("def f8(a,b,c,d,e,f,g,h) ld.log(str(a+b+c+d+e+f+g+h)) end\n");
    reset();
    expect("8 arguments", script_vm_call("f8", many, 8, g_err, sizeof(g_err)) == 0 && strstr(g_log, "28"));
}

/* ------------------------------------------------------------------ pure helpers */

static void test_allocator(void)
{
    printf("-- allocator\n");
    size_t lim = script_alloc_limit();
    size_t used0 = script_alloc_used();
    script_alloc_set_limit(used0 + 4096);
    void *a = ld_be_malloc(1000);
    expect("alloc below the cap", a != NULL && ((uintptr_t)a % 16) == 0);
    void *b = ld_be_malloc(8000);
    expect("alloc above the cap returns NULL", b == NULL);
    void *a2 = ld_be_realloc(a, 100000);
    expect("failed realloc returns NULL and keeps the old block valid", a2 == NULL);
    memset(a, 7, 1000);
    a2 = ld_be_realloc(a, 2000);
    expect("realloc within the cap works", a2 != NULL && ((unsigned char *)a2)[999] == 7);
    expect("accounting includes headers", script_alloc_used() >= used0 + 2000);
    ld_be_free(a2);
    expect("free returns the bytes", script_alloc_used() == used0);
    void *d = ld_be_realloc(NULL, 10);
    expect("realloc(NULL) = malloc", d != NULL && script_alloc_used() > used0);
    expect("realloc(p, 0) = free", ld_be_realloc(d, 0) == NULL && script_alloc_used() == used0);
    expect("huge request does not overflow", ld_be_malloc((size_t)-1) == NULL);
    script_alloc_set_limit(lim);
}

static void test_logbuf(void)
{
    printf("-- log ring / device restart\n");
    script_logbuf_t lb = { calloc(SCRIPT_LOG_ENTRIES, sizeof(script_log_entry_t)), 0 };
    script_log_entry_t e;
    expect("empty ring: nothing to read", script_logbuf_first(&lb, 0) == 1 && !script_logbuf_get(&lb, 1, &e));
    for (int i = 1; i <= 10; i++) {
        char m[20];
        snprintf(m, sizeof(m), "line %d", i);
        script_logbuf_push(&lb, (uint32_t)i, m);
    }
    expect("since=0 starts at 1", script_logbuf_first(&lb, 0) == 1);
    expect("since=7 starts at 8", script_logbuf_first(&lb, 7) == 8);
    expect("since=head: nothing new (first = head+1)", script_logbuf_first(&lb, 10) == 11);
    expect("get returns the text", script_logbuf_get(&lb, 10, &e) && !strcmp(e.msg, "line 10") && e.seq == 10);
    /* the device restarted: the client still has since=500 but the new boot only has 10 lines */
    expect("since > head (restart): start again from the oldest line", script_logbuf_first(&lb, 500) == 1);
    for (int i = 11; i <= 200; i++) {
        script_logbuf_push(&lb, (uint32_t)i, "x");
    }
    expect("wrapped ring: oldest available is head-63", script_logbuf_first(&lb, 0) == 200 - SCRIPT_LOG_ENTRIES + 1);
    expect("overwritten line is gone", !script_logbuf_get(&lb, 100, &e) && script_logbuf_get(&lb, 200, &e));
    expect("since > head after wrap", script_logbuf_first(&lb, 100000) == 200 - SCRIPT_LOG_ENTRIES + 1);
    expect("since = UINT32_MAX does not wrap", script_logbuf_first(&lb, 0xFFFFFFFFu) == 200 - SCRIPT_LOG_ENTRIES + 1);
    char longline[400];
    memset(longline, 'z', sizeof(longline) - 1);
    longline[sizeof(longline) - 1] = 0;
    script_logbuf_push(&lb, 1, longline);
    expect("over-long line is truncated, NUL-terminated", script_logbuf_get(&lb, 201, &e) && strlen(e.msg) == SCRIPT_LOG_LEN - 1);
    free(lb.e);
}

/* REQ-0016 */
static void test_safe_mode(void)
{
    printf("-- safe mode state machine\n");
    script_safe_rtc_t r;
    memset(&r, 0xAA, sizeof(r));
    expect("power-on: garbage RTC is ignored", !script_safe_on_boot(&r, SCRIPT_BOOT_COLD) && r.magic == SCRIPT_SAFE_MAGIC && r.crashes == 0);
    script_safe_set_running(&r, true);
    expect("panic while script code ran -> safe mode", script_safe_on_boot(&r, SCRIPT_BOOT_CRASH) && r.crashes == 1 && r.running == 0);
    expect("panic while idle (not the script's fault) -> normal boot", !script_safe_on_boot(&r, SCRIPT_BOOT_CRASH));
    script_safe_set_running(&r, true);
    expect("software restart while running is not a crash", !script_safe_on_boot(&r, SCRIPT_BOOT_OTHER));
    script_safe_set_running(&r, true);
    expect("crash counter accumulates", script_safe_on_boot(&r, SCRIPT_BOOT_CRASH) && r.crashes == 2);
    script_safe_set_running(&r, true);
    r.magic = 0x1234;
    expect("corrupt magic: not trusted", !script_safe_on_boot(&r, SCRIPT_BOOT_CRASH) && r.crashes == 0);
    script_safe_set_running(&r, true);
    expect("power cycle clears the marker", !script_safe_on_boot(&r, SCRIPT_BOOT_COLD) && r.running == 0);
    script_safe_force_next_boot(&r);
    expect("NVS write failed: the next software restart still enters safe mode", script_safe_on_boot(&r, SCRIPT_BOOT_OTHER) && r.force_safe == 0);
    expect("... and only that once", !script_safe_on_boot(&r, SCRIPT_BOOT_OTHER));
    script_safe_force_next_boot(&r);
    expect("power-on does not trust the marker", !script_safe_on_boot(&r, SCRIPT_BOOT_COLD) && r.force_safe == 0);
    {   /* quarantine latch: once the supervisor committed to a restart, a Web UI "clear" must be refused */
        script_latch_t l = { 0 };
        expect("latch: clear allowed while no restart is committed", !script_latch_is_set(&l) && script_safe_clear_allowed(&l));
        script_latch_set(&l);
        expect("latch: clear refused once the restart into safe mode is committed", script_latch_is_set(&l) && !script_safe_clear_allowed(&l));
        script_latch_set(&l);
        expect("latch: stays set (idempotent, never cleared during this boot)", !script_safe_clear_allowed(&l));
    }

    /* hard-stop streak: an unrelated handler that keeps succeeding must not end it */
    script_streak_t st = { 0, "" };
    expect("first hard stop of on_knob", script_streak_abort(&st, "on_knob") == 1);
    script_streak_ok(&st, "on_page");
    script_streak_ok(&st, "on_tick");
    expect("on_page / on_tick succeeding does not clear the streak", st.count == 1);
    expect("second hard stop of on_knob reaches 2 (safe mode)", script_streak_abort(&st, "on_knob") == 2);
    script_streak_ok(&st, "on_knob");
    expect("the stopped handler returning normally clears it", st.count == 0);
    {   /* names longer than the display buffer: matched by the full name, never by a prefix */
        const char *l1 = "handler_with_a_very_long_name_number_one";
        const char *l2 = "handler_with_a_very_long_name_number_two";   /* same first 31 characters */
        const char *p31 = "handler_with_a_very_long_name_n";            /* exactly the first 31 characters */
        script_streak_t sl = { 0, "" };
        expect("first hard stop of a long-named handler", script_streak_abort(&sl, l1) == 1);
        script_streak_ok(&sl, p31);
        script_streak_ok(&sl, l2);
        expect("a handler sharing its 31-character prefix does not clear the streak", sl.count == 1);
        script_streak_ok(&sl, l1);
        expect("the long-named handler returning normally clears it", sl.count == 0);
        script_streak_abort(&sl, l1);
        expect("the streak counts up on the same long name", script_streak_abort(&sl, l1) == 2);
    }
    {   /* 32-bit FNV-1a collision pair (both 0x81bc948e, both valid identifiers < 64 chars): compared as whole strings */
        const char *c1 = "long_handler_shared_prefix_1234pgwdobbg";
        const char *c2 = "long_handler_shared_prefix_123472qpv04n";
        script_streak_t sc = { 0, "" };
        expect("hard stop of the first colliding name", script_streak_abort(&sc, c1) == 1);
        script_streak_ok(&sc, c2);
        expect("a colliding-hash handler finishing OK does not clear the streak", sc.count == 1);
        expect("the streak still counts up on the first name", script_streak_abort(&sc, c1) == 2);
        script_streak_ok(&sc, c1);
        expect("the stopped name itself clears it", sc.count == 0);
        char big[100];
        memset(big, 'a', sizeof(big) - 1);
        big[sizeof(big) - 1] = 0;
        script_streak_abort(&sc, big);
        script_streak_ok(&sc, big);
        expect("an over-long name (cannot pass validation) never clears the streak", sc.count == 1);
    }

    /* reload generations: the boot reload (0) must not answer a user reload's waiter, cancelled ones do not run */
    script_rl_t rl;
    memset(&rl, 0, sizeof(rl));
    uint32_t g1 = script_rl_request(&rl);
    expect("generations start at 1", g1 == 1);
    expect("boot reload (gen 0) is not published", !script_rl_publish(&rl, 0) && !script_rl_is_done(&rl, g1));
    expect("user reload is published and recognised", script_rl_publish(&rl, g1) && script_rl_is_done(&rl, g1));
    expect("a later boot-style completion does not clobber it", !script_rl_publish(&rl, 0) && script_rl_is_done(&rl, g1));
    uint32_t g2 = script_rl_request(&rl);
    script_rl_cancel(&rl, g2);
    expect("a cancelled request does not run, the boot request always does", !script_rl_should_run(&rl, g2) && script_rl_should_run(&rl, 0));
    uint32_t g3 = script_rl_request(&rl);
    expect("a newer request runs after a cancellation", script_rl_should_run(&rl, g3) && !script_rl_is_done(&rl, g2));
    expect("nobody asked for a stop", !script_rl_take_stop(&rl));
    script_rl_want_stop(&rl);
    uint32_t g4 = script_rl_request(&rl);           /* its event: its waiter gives up, then that of a reload behind it */
    script_rl_cancel(&rl, g4);
    script_rl_cancel(&rl, script_rl_request(&rl));
    expect("a stop outlives the requests that were given up, and runs once", !script_rl_should_run(&rl, g4) && script_rl_take_stop(&rl) && !script_rl_take_stop(&rl));
    rl.req_gen = 0xffffffffu;
    expect("generation wraps past 0", script_rl_request(&rl) == 1);
}

/* ------------------------------------------------------------------ runner */

typedef struct {
    void *stack_lo;
    size_t stack_size;
} ctx_t;


/* ---- safe-mode enter/clear interleavings (single-threaded replay: a step hook runs the other side at a chosen point) */
typedef struct {
    bool nvs, ram, rtc_force, commit, held, nvs_fail;
    int invariant_bad;           /* >0: a state with gen>0 but active==0 was observable while an enter was in flight */
    int hook_at;                 /* step to inject at (-1: none) */
    int inject_enter;            /* 1: inject an enter, 0: inject a clear */
    int inject_latch;            /* 1: set the reboot latch instead */
    int inject_commit;           /* 1: run the whole supervisor commit_reboot path */
    bool fired, watch_inv;
    int inner_result;
    script_safe_ctl_t *ctl;
    const script_safe_ops_t *ops;
} race_t;

static int r_nvs(void *c, bool on) { race_t *r = c; if (r->nvs_fail) { return 1; } r->nvs = on; return 0; }
static void r_ram(void *c, bool on) { ((race_t *)c)->ram = on; }
static void r_rtc(void *c, bool on) { ((race_t *)c)->rtc_force = on; }
static void r_commit(void *c) { ((race_t *)c)->commit = true; }
/* non-reentrant: a second taker "times out" (that is the lock-free enter) */
static bool r_lock(void *c) { race_t *r = c; if (r->held) { return false; } r->held = true; return true; }
static void r_unlock(void *c) { ((race_t *)c)->held = false; }
static void r_step(void *c, script_safe_step_t s)
{
    race_t *r = c;
    if (r->watch_inv && s >= SCRIPT_SAFE_STEP_ENTER_BUMPED && s <= SCRIPT_SAFE_STEP_ENTER_WRITTEN) {
        uint32_t w = script_safe_ctl_word(r->ctl);
        if (SCRIPT_SAFE_GEN(w) != 0 && SCRIPT_SAFE_ACTIVE(w) == 0) {
            r->invariant_bad++;
        }
    }
    if (r->fired || (int)s != r->hook_at) {
        return;
    }
    r->fired = true;
    if (r->inject_commit) {
        script_safe_ctl_commit_reboot(r->ctl, r->ops);
    } else if (r->inject_latch) {
        script_latch_set(&r->ctl->latch);
    } else if (r->inject_enter) {
        script_safe_ctl_enter(r->ctl, r->ops);
    } else {
        r->inner_result = script_safe_ctl_clear(r->ctl, r->ops, NULL);
    }
}

static void test_safe_race(void)
{
    printf("-- safe mode enter/clear interleavings\n");
    int bad = 0, cases = 0;
    /* a clear interrupted at every step by an enter (taking the lock-free path when the clear holds the lock) */
    for (int at = SCRIPT_SAFE_STEP_CLEAR_SNAPSHOT; at <= SCRIPT_SAFE_STEP_CLEAR_RAM; at++) {
        script_safe_ctl_t ctl = { 0, { 0 } };
        race_t r = { .nvs = true, .ram = true, .hook_at = at, .inject_enter = 1, .ctl = &ctl };
        script_safe_ops_t ops = { &r, r_nvs, r_ram, r_rtc, r_lock, r_unlock, r_commit, r_step };
        r.ops = &ops;
        script_safe_clear_t res = script_safe_ctl_clear(&ctl, &ops, NULL);
        cases++;
        if (!(r.nvs && r.ram && r.fired && res == SCRIPT_CLEAR_RACED && !r.held && r.nvs == r.ram)) {
            printf("  clear interrupted at step %d by enter: nvs=%d ram=%d res=%d\n", at, r.nvs, r.ram, (int)res);
            bad++;
        }
    }
    /* an enter interrupted at every step by a clear: the clear must not leave NVS != RAM, and while the enter is in
     * flight it must refuse (nothing changed) */
    for (int at = SCRIPT_SAFE_STEP_ENTER_BUMPED; at <= SCRIPT_SAFE_STEP_ENTER_DONE; at++) {
        script_safe_ctl_t ctl = { 0, { 0 } };
        race_t r = { .nvs = false, .ram = false, .hook_at = at, .ctl = &ctl };
        script_safe_ops_t ops = { &r, r_nvs, r_ram, r_rtc, r_lock, r_unlock, r_commit, r_step };
        r.ops = &ops;
        script_safe_ctl_enter(&ctl, &ops);
        cases++;
        bool in_flight = at != SCRIPT_SAFE_STEP_ENTER_DONE;
        if (r.nvs != r.ram || (in_flight && (!r.nvs || r.inner_result != SCRIPT_CLEAR_REFUSED))) {
            printf("  enter interrupted at step %d by clear: nvs=%d ram=%d inner=%d\n", at, r.nvs, r.ram, r.inner_result);
            bad++;
        }
    }
    expect("every interleaving of clear and enter ends with NVS == RAM (true while an enter overlapped)", bad == 0 && cases == 10);

    {   /* CodeRabbit round 3: clear passed active==0, enter wrote NVS=true and bumped, clear writes false, enter sets RAM
         * and finishes. Replayed as: clear paused after its pre-check, enter runs entirely (it can take the lock) */
        script_safe_ctl_t ctl = { 0, { 0 } };
        race_t r = { .nvs = true, .ram = true, .hook_at = SCRIPT_SAFE_STEP_CLEAR_CHECKED, .inject_enter = 1, .ctl = &ctl };
        script_safe_ops_t ops = { &r, r_nvs, r_ram, r_rtc, r_lock, r_unlock, r_commit, r_step };
        r.ops = &ops;
        expect("enter completing between the pre-check and the writes: clear fails, safe mode kept",
               script_safe_ctl_clear(&ctl, &ops, NULL) == SCRIPT_CLEAR_RACED && r.nvs && r.ram && r.rtc_force);
    }
    {   /* enter's bump lands after clear's pre-check read but its writes finish before clear's NVS write */
        script_safe_ctl_t ctl = { 0, { 0 } };
        race_t r = { .nvs = true, .ram = true, .hook_at = SCRIPT_SAFE_STEP_CLEAR_LOCKED, .inject_enter = 1, .ctl = &ctl };
        script_safe_ops_t ops = { &r, r_nvs, r_ram, r_rtc, r_lock, r_unlock, r_commit, r_step };
        r.ops = &ops;
        expect("lock-free enter completes while clear holds the lock: still safe afterwards",
               script_safe_ctl_clear(&ctl, &ops, NULL) == SCRIPT_CLEAR_RACED && r.nvs && r.ram);
    }
    {   /* reboot latch set mid-clear (the last check) */
        script_safe_ctl_t ctl = { 0, { 0 } };
        race_t r = { .nvs = true, .ram = true, .hook_at = SCRIPT_SAFE_STEP_CLEAR_RAM, .inject_latch = 1, .ctl = &ctl };
        script_safe_ops_t ops = { &r, r_nvs, r_ram, r_rtc, r_lock, r_unlock, r_commit, r_step };
        r.ops = &ops;
        expect("latch set during a clear: re-asserted and reported as a committed restart",
               script_safe_ctl_clear(&ctl, &ops, NULL) == SCRIPT_CLEAR_REBOOT && r.nvs && r.ram && r.rtc_force);
        expect("latch set: a later clear is refused without touching anything",
               script_safe_ctl_clear(&ctl, &ops, NULL) == SCRIPT_CLEAR_REBOOT && r.nvs && r.ram);
    }
    {   /* CodeRabbit 4958679758: enter used to do gen++ then (later) active++; a clear reading in between saw the new gen with
         * active==0, wrote NVS=false while the enter wrote true, and returned OK with NVS=true / RAM=false. gen and active
         * are now one word: no step of an enter can be observed with gen>0 and active==0. */
        script_safe_ctl_t ctl = { 0, { 0 } };
        race_t r = { .hook_at = -1, .watch_inv = true, .ctl = &ctl };
        script_safe_ops_t ops = { &r, r_nvs, r_ram, r_rtc, r_lock, r_unlock, r_commit, r_step };
        r.ops = &ops;
        script_safe_ctl_enter(&ctl, &ops);
        expect("enter: gen and active move together (never gen>0 with active==0 before the enter finishes)",
               r.invariant_bad == 0 && SCRIPT_SAFE_GEN(script_safe_ctl_word(&ctl)) == 1 && SCRIPT_SAFE_ACTIVE(script_safe_ctl_word(&ctl)) == 0);
        ctl.w = (0xFFFFu << 16);
        uint32_t before = script_safe_ctl_word(&ctl);
        script_safe_ctl_enter(&ctl, &ops);
        expect("gen wraps without touching active", SCRIPT_SAFE_GEN(script_safe_ctl_word(&ctl)) == 0 && SCRIPT_SAFE_ACTIVE(script_safe_ctl_word(&ctl)) == 0 &&
               script_safe_ctl_word(&ctl) != before);
    }
    {   /* the exact interleaving of 4958679758, replayed: clear starts (snapshot), an enter bumps, clear's writes overlap the
         * enter's writes (the lock is taken by the clear, so the enter runs lock-free), clear ends: must not report OK */
        script_safe_ctl_t ctl = { 0, { 0 } };
        race_t r = { .nvs = true, .ram = true, .hook_at = SCRIPT_SAFE_STEP_CLEAR_NVS, .inject_enter = 1, .ctl = &ctl };
        script_safe_ops_t ops = { &r, r_nvs, r_ram, r_rtc, r_lock, r_unlock, r_commit, r_step };
        r.ops = &ops;
        expect("4958679758: enter between clear's NVS=false and RAM=false: RACED, NVS == RAM == true",
               script_safe_ctl_clear(&ctl, &ops, NULL) == SCRIPT_CLEAR_RACED && r.nvs && r.ram);
    }
    {   /* CodeRabbit 4958838627: the supervisor committed; the restart completes while a stalled clear still has to write.
         * Whatever the clear writes afterwards, the RTC commit marker (never touched by clear) already quarantines the
         * next boot; the clear itself reports REBOOT. Hook at every clear step and at both commit steps. */
        int ok = 1;
        for (int at = SCRIPT_SAFE_STEP_CLEAR_SNAPSHOT; at <= SCRIPT_SAFE_STEP_CLEAR_RAM; at++) {
            script_safe_ctl_t ctl = { 0, { 0 } };
            race_t r = { .nvs = false, .ram = false, .hook_at = at, .inject_commit = 1, .ctl = &ctl };
            script_safe_ops_t ops = { &r, r_nvs, r_ram, r_rtc, r_lock, r_unlock, r_commit, r_step };
            r.ops = &ops;
            script_safe_clear_t res = script_safe_ctl_clear(&ctl, &ops, NULL);
            script_safe_rtc_t rtc;
            memset(&rtc, 0, sizeof(rtc));
            rtc.magic = SCRIPT_SAFE_MAGIC;
            rtc.commit_safe = r.commit ? 1u : 0u;
            rtc.force_safe = r.rtc_force ? 1u : 0u;
            if (!(r.commit && res == SCRIPT_CLEAR_REBOOT && r.nvs && r.ram && script_safe_on_boot(&rtc, SCRIPT_BOOT_OTHER))) {
                printf("  clear interrupted at step %d by commit_reboot: res=%d nvs=%d ram=%d commit=%d\n", at, (int)res, r.nvs, r.ram, r.commit);
                ok = 0;
            }
        }
        expect("commit_reboot during a clear at every step: REBOOT, state re-asserted, RTC commit marker set, next boot quarantines", ok);
        /* clear's last write lands after the restart: model "restart completed" right after the clear's RAM step by
         * looking at the persistent state only (RTC marker): it survives rtc_force(false) */
        script_safe_ctl_t ctl = { 0, { 0 } };
        race_t r = { .nvs = true, .ram = true, .hook_at = SCRIPT_SAFE_STEP_CLEAR_RAM, .inject_commit = 1, .ctl = &ctl };
        script_safe_ops_t ops = { &r, r_nvs, r_ram, r_rtc, r_lock, r_unlock, r_commit, r_step };
        r.ops = &ops;
        script_safe_clear_t res = script_safe_ctl_clear(&ctl, &ops, NULL);
        expect("commit marker survives the clear's rtc_force(false) even if the restart wins the race",
               r.commit && res == SCRIPT_CLEAR_REBOOT);
        /* commit_reboot interrupted at its own steps by a clear */
        script_safe_ctl_t c3 = { 0, { 0 } };
        race_t r3 = { .nvs = true, .ram = true, .hook_at = SCRIPT_SAFE_STEP_COMMIT_LATCHED, .ctl = &c3 };
        script_safe_ops_t o3 = { &r3, r_nvs, r_ram, r_rtc, r_lock, r_unlock, r_commit, r_step };
        r3.ops = &o3;
        script_safe_ctl_commit_reboot(&c3, &o3);
        expect("a clear right after the latch (before anything else) is refused as REBOOT, nothing changed, then enter wins",
               r3.inner_result == SCRIPT_CLEAR_REBOOT && r3.nvs && r3.ram && r3.commit);
        script_safe_ctl_t c4 = { 0, { 0 } };
        race_t r4 = { .nvs = true, .ram = true, .hook_at = SCRIPT_SAFE_STEP_COMMIT_MARKED, .ctl = &c4 };
        script_safe_ops_t o4 = { &r4, r_nvs, r_ram, r_rtc, r_lock, r_unlock, r_commit, r_step };
        r4.ops = &o4;
        script_safe_ctl_commit_reboot(&c4, &o4);
        expect("a clear between marker and enter is refused as REBOOT too", r4.inner_result == SCRIPT_CLEAR_REBOOT && r4.nvs && r4.ram);
    }
    {   /* distinct codes: an enter that does not restart is retriable (REFUSED / RACED), a committed restart is REBOOT */
        script_safe_ctl_t ctl = { 0, { 0 } };
        race_t r = { .nvs = true, .ram = true, .hook_at = SCRIPT_SAFE_STEP_ENTER_NVS, .ctl = &ctl };
        script_safe_ops_t ops = { &r, r_nvs, r_ram, r_rtc, r_lock, r_unlock, r_commit, r_step };
        r.ops = &ops;
        script_safe_ctl_enter(&ctl, &ops);
        expect("clear during a plain enter: REFUSED (retriable), not REBOOT", r.inner_result == SCRIPT_CLEAR_REFUSED && !r.commit);
    }
    {   /* boot side: the commit marker alone forces safe mode once; not on power-on */
        script_safe_rtc_t rtc;
        memset(&rtc, 0, sizeof(rtc));
        script_safe_on_boot(&rtc, SCRIPT_BOOT_COLD);
        script_safe_commit_next_boot(&rtc);
        expect("commit marker: next software restart boots in safe mode", script_safe_on_boot(&rtc, SCRIPT_BOOT_OTHER) && rtc.commit_safe == 0);
        expect("... once", !script_safe_on_boot(&rtc, SCRIPT_BOOT_OTHER));
        script_safe_commit_next_boot(&rtc);
        expect("power-on does not trust the commit marker", !script_safe_on_boot(&rtc, SCRIPT_BOOT_COLD) && rtc.commit_safe == 0);
    }
    {   /* no race: clear succeeds, a failing NVS keeps safe mode, a busy lock changes nothing, enter falls back to RTC */
        script_safe_ctl_t ctl = { 0, { 0 } };
        race_t r = { .nvs = true, .ram = true, .rtc_force = true, .hook_at = -1, .ctl = &ctl };
        script_safe_ops_t ops = { &r, r_nvs, r_ram, r_rtc, r_lock, r_unlock, r_commit, NULL };
        r.ops = &ops;
        r.nvs_fail = true;
        int ne = 0;
        expect("NVS write failure: clear fails and changes nothing",
               script_safe_ctl_clear(&ctl, &ops, &ne) == SCRIPT_CLEAR_NVS && ne == 1 && r.nvs && r.ram && !r.held);
        r.nvs_fail = false;
        r.held = true;
        expect("lock busy: clear fails and changes nothing", script_safe_ctl_clear(&ctl, &ops, NULL) == SCRIPT_CLEAR_BUSY && r.nvs && r.ram);
        r.held = false;
        expect("uncontended clear succeeds", script_safe_ctl_clear(&ctl, &ops, NULL) == SCRIPT_CLEAR_OK && !r.nvs && !r.ram && !r.rtc_force);
        r.nvs_fail = true;
        script_safe_ctl_enter(&ctl, &ops);
        expect("enter with failing NVS still sets RAM and the RTC marker", r.ram && r.rtc_force && !r.nvs && SCRIPT_SAFE_ACTIVE(script_safe_ctl_word(&ctl)) == 0);
    }
}

static void *runner(void *arg)
{
    ctx_t *c = arg;
    /* same wiring as script_task() in the firmware */
    const char *g = getenv("HARDENING_GUARD_KB");     /* experiment: 0 = no allocator stack guard (expect a crash) */
    script_alloc_set_stack_guard(g && atoi(g) == 0 ? NULL : c->stack_lo, g ? (size_t)atoi(g) * 1024 : STACK_RESERVE);
    script_vm_set_host(&HOST);
    script_vm_set_budget(300);
    script_alloc_set_limit(HEAP_CAP);
    expect("open vm", fresh());
    test_allocator();
    size_t used_after_alloc_test = script_alloc_used();
    test_logbuf();
    test_safe_mode();
    test_safe_race();
    test_include();
    test_tostring();
    test_alloc_free_recursion();
    test_gc_halt();
    test_gc_halt_caught();
    test_error_report_safe();
    test_gc_deep_compare();
    test_http_gc_abort();
    test_defer_no_double_free();
    test_http_full_heap();
    test_json();
    test_memory();
    test_args();
    test_swallowed_timeout();
    test_teardown();
    test_parser_depth();
    test_long_args();
    script_vm_close();
    expect("everything released at the end", script_alloc_used() <= used_after_alloc_test);
    return NULL;
}

int main(void)
{
    const char *kb = getenv("HARDENING_STACK_KB");
    size_t size = (size_t)(kb ? atoi(kb) : 32) * 1024;
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    /* [guard page][stack]: touching below the stack faults instead of silently corrupting memory */
    unsigned char *map = mmap(NULL, size + page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (map == MAP_FAILED || mprotect(map, page, PROT_NONE) != 0) {
        perror("mmap");
        return 2;
    }
    unsigned char *lo = map + page;
    memset(lo, 0xA5, size);
    pthread_attr_t at;
    int e;
    /* A test that silently runs on another stack than the one it reports (e.g. HARDENING_STACK_KB=8: EINVAL, the thread
     * then gets the 8MB default) proves nothing: every setup failure ends the run. */
    if ((e = pthread_attr_init(&at)) != 0) {
        fprintf(stderr, "pthread_attr_init: %s\n", strerror(e));
        return 2;
    }
    if ((e = pthread_attr_setstack(&at, lo, size)) != 0) {
        fprintf(stderr, "pthread_attr_setstack(%zu bytes): %s\n", size, strerror(e));
        return 2;
    }
    ctx_t c = { lo, size };
    pthread_t th;
    if ((e = pthread_create(&th, &at, runner, &c)) != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(e));
        return 2;
    }
    if ((e = pthread_join(th, NULL)) != 0) {
        fprintf(stderr, "pthread_join: %s\n", strerror(e));
        return 2;
    }
    pthread_attr_destroy(&at);

    size_t untouched = 0;
    while (untouched < size && lo[untouched] == 0xA5) {
        untouched++;
    }
    size_t used = size - untouched;
    printf("stack: %zu of %zu bytes used at the high-water mark (%zu%%), allocator stack refusals: %zu\n",
           used, size, used * 100 / size, script_alloc_stack_refusals());
    /* The guard reserves STACK_RESERVE bytes; real use must stay clear of the bottom by a margin (frames between
     * allocations, libc). Under ASan the frames are bigger, hence the separate (larger) stack in run_host_test.sh. */
    expect("stack high-water mark leaves at least 1KB of headroom", untouched >= 1024);
    printf(g_fail ? "FAILED (%d)\n" : "ALL PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
