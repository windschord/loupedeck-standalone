#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "crashlog.h"

const char *crash_kind_name(int kind)
{
    static const char *const names[] = { "none", "panic", "watchdog", "script_stuck", "script_hang", "brownout" };
    return kind >= 0 && kind < (int)(sizeof(names) / sizeof(names[0])) ? names[kind] : "unknown";
}

uint32_t crash_fnv(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    while (n--) {
        h = (h ^ (uint8_t)*s++) * 16777619u;
    }
    return h;
}

void crash_str(char *dst, const char *src, size_t n)
{
    size_t i = 0;
    for (; src && src[i] && i + 1 < n; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[i] = c < 0x20 || c == 0x7f ? '?' : (char)c;     /* bytes >= 0x80 stay: UTF-8 */
    }
    dst[i] = 0;
}

/* RTC memory is not cleared by anybody else: never trust that a string ends. */
#define TERMINATE(a) ((a)[sizeof(a) - 1] = 0)

/* REQ-0030 */
crash_kind_t crash_evaluate(crash_ctx_t *c, bool crash_reset, bool wdt_reset, bool brownout)
{
    crash_summary_t *s = &c->s;
    int kind = CRASH_NONE;
    if (crash_reset) {
        kind = CRASH_PANIC;
    } else if (wdt_reset) {
        kind = CRASH_WATCHDOG;      /* panic_valid as well if the interrupt watchdog got to run the panic handler */
    } else if (brownout) {
        kind = CRASH_BROWNOUT;
    } else if (s->kind == CRASH_STUCK) {
        kind = CRASH_STUCK;         /* crashlog_stuck() and then a software restart */
    }
    s->kind = (uint8_t)kind;
    TERMINATE(s->fw);
    TERMINATE(s->task);
    TERMINATE(s->handler);
    TERMINATE(s->native);
    TERMINATE(s->source);
    TERMINATE(s->detail);
    for (int i = 0; i < CRASH_LOG_LINES; i++) {
        TERMINATE(c->log[i]);
    }
    for (int i = 0; i < CRASH_INPUTS; i++) {
        TERMINATE(c->input[i].what);
    }
    if (c->stack_words > CRASH_STACK_WORDS) {
        c->stack_words = 0;
    }
    if (c->panic_valid != 1) {
        c->panic_valid = 0;
        c->stack_words = 0;
    }
    if (c->panic_valid) {
        s->pc = c->regs[0];
        s->ra = c->regs[1];
        s->cause = c->regs[34];
        s->addr = c->regs[35];
    }
    return (crash_kind_t)kind;
}

bool crash_is_loop(const crash_summary_t *a, const crash_summary_t *b)
{
    return a->uptime_s < CRASH_LOOP_S && b->uptime_s < CRASH_LOOP_S && a->kind == b->kind && a->pc == b->pc && a->ra == b->ra &&
           a->cause == b->cause && memcmp(a->elf_sha, b->elf_sha, sizeof(a->elf_sha)) == 0 && strcmp(a->detail, b->detail) == 0 &&
           strcmp(a->handler, b->handler) == 0 && a->script_hash == b->script_hash && a->line == b->line &&
           strcmp(a->source, b->source) == 0;
}

bool crash_store_count(uint32_t n)
{
    while (n >= 10 && n % 10 == 0) {
        n /= 10;
    }
    return n == 1;
}

typedef struct {
    char *p;
    size_t n, len;
} out_t;

static void put(out_t *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void put(out_t *o, const char *fmt, ...)
{
    if (o->n + 1 >= o->len) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(o->p + o->n, o->len - o->n, fmt, ap);
    va_end(ap);
    if (r > 0) {
        o->n += (size_t)r < o->len - o->n ? (size_t)r : o->len - o->n - 1;
    }
}

/* REQ-0030: everything needed to find the cause later, without the device */
size_t crash_format(const crash_ctx_t *c, char *out, size_t len)
{
    const crash_summary_t *s = &c->s;
    out_t o = { out, 0, len };
    if (len) {
        out[0] = 0;
    }
    put(&o, "crash: %" PRIu32 "\nkind: %s\nreset_reason: %u\n", s->id, crash_kind_name(s->kind), s->reset_reason);
    put(&o, "detail: %s\nfirmware: %s\nelf_sha256: ", s->detail, s->fw);
    for (size_t i = 0; i < sizeof(s->elf_sha); i++) {
        put(&o, "%02x", s->elf_sha[i]);
    }
    char when[32] = "unknown";
    if (s->time > 0) {
        time_t t = (time_t)s->time;
        struct tm tm;
        gmtime_r(&t, &tm);
        strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &tm);
    }
    put(&o, "\ntime: %s\nuptime_s: %" PRIu32 "\npage: %d\n", when, s->uptime_s, s->page);
    put(&o, "script_handler: %s\nscript_native: %s\nscript_at: %s:%u\nmain_be_fnv1a: %08" PRIx32 "\n", s->handler, s->native,
        s->source, s->line, s->script_hash);
    put(&o, "heap_internal_free: %" PRIu32 "\nheap_internal_min: %" PRIu32 "\nheap_psram_free: %" PRIu32 "\nheap_script_used: %" PRIu32
        "\n", s->heap_int, s->heap_int_min, s->heap_psram, s->heap_vm);
    put(&o, "pc: %08" PRIx32 "\nra: %08" PRIx32 "\ncause: %" PRIu32 "\naddr: %08" PRIx32 "\n", s->pc, s->ra, s->cause, s->addr);
    if (s->repeats) {
        put(&o, "repeats: %" PRIu32 " or more (crash loop, only the first one is recorded)\n", s->repeats);
    }
    if (s->task[0] && !c->panic_valid) {
        put(&o, "task: %s\ncore: %u\n", s->task, s->core);
    }

    if (c->panic_valid) {
        static const char *const reg[CRASH_REGS] = {
            "mepc", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7", "s2",
            "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6", "mstatus", "mtvec", "mcause",
            "mtval", "mhartid",
        };
        put(&o, "\n[registers]\ntask: %s\ncore: %u\n", s->task, s->core);
        for (int i = 0; i < CRASH_REGS; i++) {
            put(&o, "%s=%08" PRIx32 "%s", reg[i], c->regs[i], i % 6 == 5 || i == CRASH_REGS - 1 ? "\n" : " ");
        }
        /* The return addresses are in here: riscv32-esp-elf-addr2line -pfiaC -e loupedeck-standalone.elf <words 0x4...> */
        put(&o, "\n[stack]\n");
        for (uint32_t i = 0; i < c->stack_words; i++) {
            if (i % 8 == 0) {
                put(&o, "%s%08" PRIx32 ":", i ? "\n" : "", c->stack_addr + i * 4);
            }
            put(&o, " %08" PRIx32, c->stack[i]);
        }
        put(&o, "\n");
    }
    put(&o, "\n[last inputs]\n");
    uint32_t n = c->input_n < CRASH_INPUTS ? c->input_n : CRASH_INPUTS;
    for (uint32_t i = c->input_n - n; i != c->input_n; i++) {
        const crash_input_t *e = &c->input[i % CRASH_INPUTS];
        put(&o, "%" PRIu32 " ms %s id=%d value=%d\n", e->t_ms, e->what, e->id, e->value);
    }
    put(&o, "\n[last script log lines]\n");
    n = c->log_n < CRASH_LOG_LINES ? c->log_n : CRASH_LOG_LINES;
    for (uint32_t i = c->log_n - n; i != c->log_n; i++) {
        put(&o, "%" PRIu32 " ms %s\n", c->log_ms[i % CRASH_LOG_LINES], c->log[i % CRASH_LOG_LINES]);
    }
    return o.n;
}
