/*
 * Safe mode: if the previous run crashed (panic / watchdog) while script code was executing, main.be is not loaded
 * automatically on this boot, so a script that kills the firmware cannot lock the user out of the Web UI.
 * Pure state machine (host-testable); persistence (RTC_NOINIT crash marker + NVS flag) lives in script_task.c.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define SCRIPT_SAFE_MAGIC 0x5AFE5C42u   /* bumped when the layout below grew (an old image is not trusted) */

/* Lives in RTC_NOINIT memory: survives panic/WDT/software resets, contents are undefined after power-on. */
typedef struct {
    uint32_t magic;
    uint32_t running;       /* 1 while any script code (load/handler) is executing */
    uint32_t crashes;       /* crash resets attributed to script execution since the last clear */
    uint32_t force_safe;    /* the NVS flag could not be written: enter safe mode on the next (non-power-on) boot anyway */
} script_safe_rtc_t;

typedef enum {
    SCRIPT_BOOT_COLD = 0,   /* power-on / unknown: RTC contents are not trustworthy */
    SCRIPT_BOOT_CRASH,      /* panic, interrupt/task/other watchdog */
    SCRIPT_BOOT_OTHER,      /* software restart, brown-out, deep sleep, ... */
} script_boot_kind_t;

/** Evaluate the previous run. True: it crashed while script code was running -> enter safe mode. */
bool script_safe_on_boot(script_safe_rtc_t *rtc, script_boot_kind_t kind);
/** Safe mode could not be made persistent in NVS: leave a marker in RTC memory that survives the software restart
 *  (esp_restart(), which is not a crash reset), so the next boot still starts in safe mode. */
void script_safe_force_next_boot(script_safe_rtc_t *rtc);
/** Marks script code as running / idle (call around every VM execution). */
void script_safe_set_running(script_safe_rtc_t *rtc, bool running);

/* ---- reload request bookkeeping (pure, host-tested; script_task.c holds the lock around it) ----
 * Every user reload gets a generation >= 1. The boot-time reload (generation 0) and requests whose waiter gave up are
 * never published to a waiter, so one request can not be answered with another's result. */
typedef struct {
    uint32_t req_gen;       /* last generation handed out */
    uint32_t cancelled;     /* requests with generation <= this are dropped unrun (cancel only helps before they start) */
    uint32_t done_gen;      /* generation of the last published result */
} script_rl_t;

uint32_t script_rl_request(script_rl_t *rl);                       /* next generation (never 0) */
bool script_rl_should_run(const script_rl_t *rl, uint32_t gen);    /* false: its waiter already gave up */
bool script_rl_publish(script_rl_t *rl, uint32_t gen);             /* false for gen 0 (boot): nothing to publish */
bool script_rl_is_done(const script_rl_t *rl, uint32_t gen);
void script_rl_cancel(script_rl_t *rl, uint32_t gen);

/* ---- hard-stop streak ----
 * Consecutive hard stops count towards safe mode. Only the handler that was stopped returning normally later ends the
 * streak: an unrelated handler that keeps succeeding (on_tick, the on_page that recovery itself triggers) must not hide
 * a script that hangs on every knob turn. */
#define SCRIPT_FN_NAME_MAX 63   /* longest handler / action function name (act_validate rejects longer ones) */
typedef struct {
    int count;
    char what[SCRIPT_FN_NAME_MAX + 1];   /* the full name of the stopped handler, compared as a whole string */
} script_streak_t;

int script_streak_abort(script_streak_t *st, const char *what);    /* a handler was stopped: new count */
void script_streak_ok(script_streak_t *st, const char *what);      /* a handler returned normally */

/* ---- quarantine latch ----
 * Set (never cleared during this boot) as soon as a path has decided to enter safe mode AND restart the device (the
 * supervisor timer). From then on script_safe_mode_clear() must refuse: the NVS flag / RTC marker it would erase is
 * exactly what makes the next boot quarantine the script that hung. */
typedef struct { volatile uint32_t pending; } script_latch_t;
void script_latch_set(script_latch_t *l);
bool script_latch_is_set(const script_latch_t *l);
/** Whether script_safe_mode_clear() may proceed (false while a restart into safe mode is committed). */
bool script_safe_clear_allowed(const script_latch_t *l);
