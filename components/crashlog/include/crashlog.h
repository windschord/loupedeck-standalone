/*
 * Why did it crash? Nothing can be written to flash or card at the moment of a crash, so clues are kept in RTC memory while
 * the firmware runs; that memory survives every reset except a power cycle. The next boot turns them into
 *   - a short summary in NVS (the last CRASH_SLOTS crashes; the only copy if the card is the problem), and
 *   - <data dir>/crash/NNNNNN/ on the card: report.txt and the scripts as they were.
 * The setters are cheap, never block and may be called from any task.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CRASH_SLOTS      4
#define CRASH_KEEP_DIRS  20
#define CRASH_STACK_WORDS 384
#define CRASH_REGS       37     /* RvExcFrame: mepc, ra, sp, ... mstatus, mtvec, mcause, mtval, mhartid */
#define CRASH_LOG_LINES  16
#define CRASH_LOG_LEN    160
#define CRASH_INPUTS     12
#define CRASH_REPORT_BYTES 12288
#define CRASH_ID_MAX     999999
#define CRASH_LOOP_S     60     /* the same crash within this uptime is a crash loop: counted, not recorded again */

typedef enum {
    CRASH_NONE = 0,
    CRASH_PANIC,        /* CPU exception, abort(), failed assert */
    CRASH_WATCHDOG,     /* a watchdog reset the chip */
    CRASH_STUCK,        /* a script handler could not be stopped: deliberate restart */
    CRASH_HANG,         /* a script hung repeatedly and was put into safe mode; no restart */
    CRASH_BROWNOUT,     /* supply voltage too low */
} crash_kind_t;

struct tskTaskControlBlock;     /* TaskHandle_t; this header is also used without FreeRTOS */

/** One crash in NVS. Fixed layout: append only, and bump CRASH_SUMMARY_VERSION. */
#define CRASH_SUMMARY_VERSION 1
typedef struct {
    uint8_t version, kind, reset_reason, core;
    uint32_t id;                /* 1, 2, 3, ... */
    uint32_t uptime_s;
    int64_t time;               /* 0 = the clock was never set */
    uint8_t elf_sha[8];         /* identifies the .elf that turns pc/ra into source lines */
    char fw[24];
    uint32_t cause, pc, ra, addr;   /* mcause, mepc, ra, mtval (CRASH_PANIC) */
    char task[16];
    char handler[32];           /* script handler that was running, "" = none */
    char native[24];            /* ld.x / net.x call in progress, "" = none */
    char source[24];            /* the last known place in the script: of that call, or updated while it runs */
    uint16_t line;
    int16_t page;
    uint32_t script_hash;       /* FNV-1a of main.be */
    uint32_t heap_int, heap_int_min, heap_psram, heap_vm;
    char detail[64];            /* abort/assert text, exception name or why the script was stopped */
    uint32_t repeats;           /* crash loop: at least this many more times */
    uint32_t folder;            /* number of the folder on the card, 0: none. Usually the id, unless that was taken */
} crash_summary_t;

typedef struct {
    uint32_t t_ms;
    int16_t id, value;
    char what[8];
} crash_input_t;

/** Everything that is collected while running (RTC memory). */
typedef struct {
    uint32_t magic;
    uint32_t done;              /* evaluated at a boot: these are the remains of an old run */
    uint32_t pending_id;        /* in NVS, but not on the card yet (there was no card) */
    crash_summary_t s;          /* live values; completed at the next boot */
    uint32_t panic_valid;       /* 1: regs and stack are those of the crash */
    uint32_t regs[CRASH_REGS];
    uint32_t stack_addr, stack_words;
    uint32_t stack[CRASH_STACK_WORDS];
    uint32_t input_n, log_n;    /* total ever written; index = n % size */
    crash_input_t input[CRASH_INPUTS];
    uint32_t log_ms[CRASH_LOG_LINES];
    char log[CRASH_LOG_LINES][CRASH_LOG_LEN];
} crash_ctx_t;

/** Right after nvs_flash_init(): evaluate how the previous run ended and store the summary in NVS. */
void crashlog_boot(void);
/** Once the data directory exists: write the details of that crash to the card and start collecting for this run. */
void crashlog_start(void);

void crashlog_handler(const char *name);                            /* NULL: no script code is running */
/* name NULL: no native call (any more); src NULL: the place in the script stays the last known one */
void crashlog_native(const char *name, const char *src, int line);
void crashlog_script(uint32_t hash, uint32_t vm_heap);
void crashlog_page(int page);
void crashlog_input(const char *what, int id, int value);
void crashlog_log(uint32_t t_ms, const char *line);

/** The device is about to be restarted because `task` is stuck in a script: the next boot records it. */
void crashlog_stuck(const char *why, struct tskTaskControlBlock *task);
/** A script was put into safe mode without a restart: record it now. src, line: where the script was stopped. Script task only (writes NVS and card). */
void crashlog_hang(const char *why, const char *handler, const char *src, int line);

/** Summaries from NVS, newest first. Returns the number written to out (<= CRASH_SLOTS). */
int crashlog_list(crash_summary_t out[CRASH_SLOTS]);
/** The report of crash `id` from the card, else what NVS knows. Returns the length, 0: unknown id. */
size_t crashlog_report(uint32_t id, char *out, size_t len);

/* ---- crash_report.c: pure, tested on the host ---- */
const char *crash_kind_name(int kind);
/** Complete the summary from what the RTC memory holds. reset_* : what the reset reason says. CRASH_NONE: no crash. */
crash_kind_t crash_evaluate(crash_ctx_t *c, bool crash_reset, bool wdt_reset, bool brownout);
/** True if b is a again, both soon after a boot. (The caller knows whether there was a longer run in between.) */
bool crash_is_loop(const crash_summary_t *a, const crash_summary_t *b);
/** The count of a crash loop is stored at 1, 10, 100, ...: a loop must not wear out the flash. */
bool crash_store_count(uint32_t n);
/** Human readable report; returns the length (truncated to len - 1). */
size_t crash_format(const crash_ctx_t *c, char *out, size_t len);
uint32_t crash_fnv(const char *s, size_t n);
/** Copy at most n - 1 characters; non-printable ones become '?'. NULL = "". */
void crash_str(char *dst, const char *src, size_t n);

#ifdef __cplusplus
}
#endif
