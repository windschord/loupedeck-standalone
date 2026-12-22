/* REQ-0030: which resets count as a crash, and does the report contain what is needed to find the cause */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "crashlog.h"

static int s_fail, s_checks;
#define CHECK(cond) do { s_checks++; if (!(cond)) { s_fail++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static crash_ctx_t c;
static char out[12288];

static bool has(const char *s) { return strstr(out, s) != NULL; }

static void test_evaluate(void)
{
    memset(&c, 0, sizeof(c));
    CHECK(crash_evaluate(&c, false, false, false) == CRASH_NONE);       /* ordinary restart */
    c.s.kind = CRASH_STUCK;
    CHECK(crash_evaluate(&c, false, false, false) == CRASH_STUCK);
    c.s.kind = CRASH_HANG;                                              /* recorded when it happened, not again */
    CHECK(crash_evaluate(&c, false, false, false) == CRASH_NONE);
    CHECK(crash_evaluate(&c, false, true, false) == CRASH_WATCHDOG);
    CHECK(crash_evaluate(&c, false, false, true) == CRASH_BROWNOUT);
    c.s.kind = CRASH_STUCK;
    c.panic_valid = 1;
    c.regs[0] = 0x40001234;
    c.regs[1] = 0x40005678;
    c.regs[34] = 5;
    c.regs[35] = 0xdead;
    CHECK(crash_evaluate(&c, true, false, false) == CRASH_PANIC);       /* the panic wins */
    CHECK(c.s.kind == CRASH_PANIC && c.s.pc == 0x40001234 && c.s.ra == 0x40005678 && c.s.cause == 5 && c.s.addr == 0xdead);

    /* random memory: strings end, counters are in range */
    memset(&c, 0xff, sizeof(c));
    crash_evaluate(&c, true, false, false);
    CHECK(c.panic_valid == 0 && c.stack_words == 0);
    CHECK(strlen(c.s.detail) < sizeof(c.s.detail) && strlen(c.log[CRASH_LOG_LINES - 1]) < CRASH_LOG_LEN);
    size_t n = crash_format(&c, out, sizeof(out));
    CHECK(n < sizeof(out) && strlen(out) == n);
}

static void test_format(void)
{
    memset(&c, 0, sizeof(c));
    c.s.id = 7;
    c.s.kind = CRASH_PANIC;
    c.s.uptime_s = 3600;
    c.s.time = 1766366000;
    c.s.page = 2;
    c.s.line = 12;
    c.s.script_hash = 0xabcdef01;
    c.s.elf_sha[0] = 0x9f;
    strcpy(c.s.fw, "1.2.3");
    strcpy(c.s.detail, "Load access fault");
    strcpy(c.s.handler, "on_knob");
    strcpy(c.s.native, "net.http");
    strcpy(c.s.source, "main.be");
    strcpy(c.s.task, "script");
    c.panic_valid = 1;
    c.regs[0] = 0x4000beef;
    c.stack_addr = 0x4ff00000;
    c.stack_words = CRASH_STACK_WORDS;
    c.stack[9] = 0x4000cafe;
    for (int i = 0; i < CRASH_INPUTS + 3; i++) {
        crash_input_t *e = &c.input[c.input_n++ % CRASH_INPUTS];
        e->t_ms = 1000 + (uint32_t)i;
        e->id = (int16_t)i;
        strcpy(e->what, "knob");
    }
    for (int i = 0; i < CRASH_LOG_LINES + 5; i++) {
        uint32_t k = c.log_n++ % CRASH_LOG_LINES;
        c.log_ms[k] = 5000 + (uint32_t)i;
        snprintf(c.log[k], CRASH_LOG_LEN, "%-150d", i);
    }
    size_t n = crash_format(&c, out, sizeof(out));
    CHECK(strlen(out) == n && n < sizeof(out) - 1);     /* the largest report fits */
    CHECK(has("crash: 7\nkind: panic\n") && has("detail: Load access fault") && has("firmware: 1.2.3") && has("elf_sha256: 9f00"));
    CHECK(has("time: 2025-12-22T01:13:20Z") && has("uptime_s: 3600") && has("page: 2"));
    CHECK(has("script_handler: on_knob") && has("script_native: net.http") && has("script_at: main.be:12"));
    CHECK(has("main_be_fnv1a: abcdef01") && has("task: script"));
    CHECK(has("mepc=4000beef") && has("mhartid=") && has("4ff00020: 00000000 4000cafe"));
    /* the rings: oldest entries gone, order kept */
    CHECK(!has("1002 ms knob") && has("1003 ms knob id=3") && has("1014 ms knob id=14"));
    CHECK(!has("5004 ms") && has("5005 ms 5 ") && has("5020 ms 20 "));
    CHECK(strstr(out, "5005 ms") < strstr(out, "5020 ms"));

    char small[40];
    CHECK(crash_format(&c, small, sizeof(small)) == sizeof(small) - 1 && strlen(small) == sizeof(small) - 1);
    c.s.time = 0;
    c.panic_valid = 0;
    crash_format(&c, out, sizeof(out));
    CHECK(has("time: unknown") && !has("[registers]"));
}

static void test_helpers(void)
{
    char d[6];
    crash_str(d, NULL, sizeof(d));
    CHECK(d[0] == 0);
    crash_str(d, "a\nb\x7f" "cdef", sizeof(d));
    CHECK(strcmp(d, "a?b?c") == 0);
    CHECK(crash_fnv("", 0) == 2166136261u && crash_fnv("a", 1) == 0xe40c292cu);
    CHECK(strcmp(crash_kind_name(CRASH_HANG), "script_hang") == 0 && strcmp(crash_kind_name(99), "unknown") == 0 &&
          strcmp(crash_kind_name(-1), "unknown") == 0);
}

/* REQ-0030: a crash loop is counted instead of filling the flash */
static void test_loop(void)
{
    crash_summary_t a = { .kind = CRASH_PANIC, .uptime_s = 3, .pc = 0x40001234, .ra = 0x40005678, .detail = "abort()" }, b = a;
    CHECK(crash_is_loop(&a, &b));
    b.uptime_s = 5;
    CHECK(crash_is_loop(&a, &b));
    b.uptime_s = CRASH_LOOP_S;
    CHECK(!crash_is_loop(&a, &b));      /* it ran for a while in between */
    b = a;
    b.pc++;
    CHECK(!crash_is_loop(&a, &b));
    b = a;
    b.elf_sha[7] = 1;
    CHECK(!crash_is_loop(&a, &b));      /* another firmware */
    b = a;
    strcpy(b.handler, "on_tick");
    CHECK(!crash_is_loop(&a, &b));
    b = a;
    b.script_hash = 1;
    CHECK(!crash_is_loop(&a, &b));      /* another script */
    b = a;
    b.line = 7;
    CHECK(!crash_is_loop(&a, &b));
    CHECK(crash_store_count(1) && crash_store_count(10) && crash_store_count(100000));
    CHECK(!crash_store_count(0) && !crash_store_count(2) && !crash_store_count(20) && !crash_store_count(11));

    /* only the summary is known (no card, or the report was deleted) */
    memset(&c, 0, sizeof(c));
    c.s = a;
    c.s.repeats = 10;
    strcpy(c.s.task, "main");
    crash_format(&c, out, sizeof(out));
    CHECK(has("pc: 40001234\nra: 40005678\n") && has("repeats: 10 or more") && has("task: main") && !has("[registers]"));
}

int main(void)
{
    test_evaluate();
    test_format();
    test_loop();
    test_helpers();
    printf("crash tests: %d checks, %d failed\n", s_checks, s_fail);
    return s_fail ? EXIT_FAILURE : EXIT_SUCCESS;
}
