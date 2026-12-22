#pragma once
#include "crashlog.h"
#define CRASH_MAGIC (0xC4A51000u ^ (uint32_t)sizeof(crash_ctx_t))   /* another layout is not trusted */
extern crash_ctx_t crash_rtc;
extern volatile bool crash_collect;     /* false: crash_rtc still holds the previous run */

/* A crash during boot, while crash_rtc is not (yet) about this run. */
typedef struct {
    uint32_t magic;                     /* written last */
    uint32_t core;
    uint32_t regs[CRASH_REGS];
    char detail[sizeof(((crash_summary_t *)0)->detail)];
    char task[sizeof(((crash_summary_t *)0)->task)];
} crash_early_t;
#define CRASH_EARLY_MAGIC (0xEA51B007u ^ (uint32_t)sizeof(crash_early_t))
extern crash_early_t crash_early;

/** Registers and stack of a task that hangs (crash_panic.c). */
void crash_snapshot(crash_ctx_t *c, struct tskTaskControlBlock *task);
