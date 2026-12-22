/*
 * Safe mode: if the previous run crashed (panic / watchdog) while script code was executing, main.be is not loaded
 * automatically on this boot, so a script that kills the firmware cannot lock the user out of the Web UI.
 * Pure state machine (host-testable); persistence (RTC_NOINIT crash marker + NVS flag) lives in script_task.c.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define SCRIPT_SAFE_MAGIC 0x5AFE5C43u   /* bumped when the layout below grew (an old image is not trusted) */

/* Lives in RTC_NOINIT memory: survives panic/WDT/software resets, contents are undefined after power-on. */
typedef struct {
    uint32_t magic;
    uint32_t running;       /* 1 while any script code (load/handler) is executing */
    uint32_t crashes;       /* crash resets attributed to script execution since the last clear */
    uint32_t force_safe;    /* the NVS flag could not be written: enter safe mode on the next (non-power-on) boot anyway */
    uint32_t commit_safe;   /* a restart into safe mode is committed (supervisor): set first, NEVER erased by a clear */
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
/** The supervisor decided to restart into safe mode: leave a marker that no Web UI clear touches (only the next boot
 *  consumes it), so the quarantine survives even a clear whose writes land after the restart is already under way. */
void script_safe_commit_next_boot(script_safe_rtc_t *rtc);
/** The device restarts on purpose before script_init() has evaluated the previous run (it waited for an SD card): keep
 *  the verdict "crashed while script code was running" for the next boot, which only sees a software restart. */
void script_safe_carry_over(script_safe_rtc_t *rtc, script_boot_kind_t kind);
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

/* ---- safe-mode enter / clear ordering (pure logic; script_task.c supplies the real NVS / RAM / RTC setters) ----
 *
 * safe_enter() must never block the reboot path, so when it cannot get the lock within 5 s it writes lock-free; that can
 * overlap a clear() stalled while holding the lock. The protocol that keeps NVS, RAM and RTC agreeing:
 *
 * `w` is ONE 32-bit seq_cst atomic word: high 16 bits = gen (only grows, wraps), low 16 bits = active (enters in flight).
 * An enter changes both with a single fetch_add(1<<16 | 1), an exit with fetch_sub(1): there is no instant at which a
 * reader can see the new gen with the old active (or the reverse).
 *
 *   enter: w += (1<<16)|1 FIRST (before any write); [lock if obtainable]; NVS=true (RTC force marker if that fails);
 *          RAM=true; unlock; w -= 1.
 *   clear: s = w FIRST; REBOOT if the latch is set; REFUSED if active(s)>0 (nothing changed); lock; NVS=false (fails ->
 *          nothing changed); RAM=false; RTC force/crash count cleared; then re-check w != s (any enter started or is
 *          running) and, LAST, the latch: if either holds, re-assert safe mode everywhere (NVS/RAM/RTC=true) and fail
 *          (RACED: an enter overlapped, retry is fine; REBOOT: a restart is committed).
 *   commit_reboot (supervisor): latch FIRST, RTC commit marker second, then enter. The commit marker is not touched by
 *          clear and is consumed by script_safe_on_boot(), so even when the restart completes before a clear's
 *          compensation (or its NVS=false lands after the supervisor's NVS=true) the next boot still quarantines.
 *
 * Why every interleaving ends consistent. Let E be an enter and C a clear.
 *  1. E's bump happens before all E's writes, E's exit after all of them. C's final re-check follows all C's writes.
 *  2. E bumped before C's snapshot: either E is still active in the snapshot (C refuses, changes nothing; E ends
 *     true/true) or E already exited, so all E's writes precede C's: C (an explicit user clear) legitimately wins.
 *  3. E bumped after C's snapshot but before C's re-check: w != s at the re-check, whatever E's writes did relative to C's:
 *     C re-asserts true everywhere AFTER the check, E's own writes are also true: the last writer writes true.
 *  4. E bumped after C's re-check: all of E's writes come after all of C's: E wins by itself.
 *  5. Reboot: the latch is set before anything else on the watchdog path and read last by C; independently the RTC
 *     commit marker (never written by C) makes the next boot quarantine even if C's writes are the last ones to land.
 * C only ever writes false while holding the lock and always re-asserts true before reporting a race; E only writes true.
 */
typedef enum {
    SCRIPT_SAFE_STEP_ENTER_BUMPED,      /* enter: gen/active incremented, nothing written yet */
    SCRIPT_SAFE_STEP_ENTER_LOCKED,      /* enter: lock attempt done */
    SCRIPT_SAFE_STEP_ENTER_NVS,         /* enter: NVS (and RTC fallback) written, RAM not yet */
    SCRIPT_SAFE_STEP_ENTER_WRITTEN,     /* enter: RAM written, lock released, active not yet decremented */
    SCRIPT_SAFE_STEP_ENTER_DONE,        /* enter: finished */
    SCRIPT_SAFE_STEP_CLEAR_SNAPSHOT,    /* clear: g taken */
    SCRIPT_SAFE_STEP_CLEAR_CHECKED,     /* clear: active/latch pre-check passed */
    SCRIPT_SAFE_STEP_CLEAR_LOCKED,      /* clear: lock taken */
    SCRIPT_SAFE_STEP_CLEAR_NVS,         /* clear: NVS=false written */
    SCRIPT_SAFE_STEP_CLEAR_RAM,         /* clear: RAM=false, RTC cleared */
    SCRIPT_SAFE_STEP_COMMIT_LATCHED,    /* commit_reboot: latch set, nothing else yet */
    SCRIPT_SAFE_STEP_COMMIT_MARKED,     /* commit_reboot: RTC commit marker written, enter not started */
    SCRIPT_SAFE_STEP_COUNT
} script_safe_step_t;

typedef struct {
    void *ctx;
    int  (*nvs_set)(void *ctx, bool on);          /* 0 = stored */
    void (*ram_set)(void *ctx, bool on);
    void (*rtc_force)(void *ctx, bool on);        /* true: marker "enter safe mode on the next boot"; false: clear it + crash count */
    bool (*lock)(void *ctx);                      /* true = held (bounded wait inside) */
    void (*unlock)(void *ctx);                    /* only called after lock() returned true */
    void (*rtc_commit)(void *ctx);                /* RTC marker "restart into safe mode committed" (never cleared by clear) */
    void (*step)(void *ctx, script_safe_step_t s);/* optional test hook */
} script_safe_ops_t;

typedef struct {
    uint32_t w;             /* high 16 bits: gen, low 16 bits: enters in flight; one atomic word (see above) */
    script_latch_t latch;
} script_safe_ctl_t;

#define SCRIPT_SAFE_W_ENTER    ((1u << 16) | 1u)
#define SCRIPT_SAFE_ACTIVE(w)  ((w) & 0xFFFFu)
#define SCRIPT_SAFE_GEN(w)     ((w) >> 16)
uint32_t script_safe_ctl_word(const script_safe_ctl_t *c);   /* snapshot of w (tests / diagnostics) */

typedef enum {
    SCRIPT_CLEAR_OK = 0,
    SCRIPT_CLEAR_REFUSED,   /* an enter is in flight (no restart): nothing changed, retrying shortly is fine */
    SCRIPT_CLEAR_BUSY,      /* lock not obtained: nothing changed */
    SCRIPT_CLEAR_NVS,       /* NVS write failed (*nvs_err): nothing changed */
    SCRIPT_CLEAR_RACED,     /* an enter overlapped (no restart): safe mode re-asserted everywhere, retrying is fine */
    SCRIPT_CLEAR_REBOOT,    /* a restart into safe mode is committed: refused / re-asserted; clear after the restart */
} script_safe_clear_t;

void script_safe_ctl_enter(script_safe_ctl_t *c, const script_safe_ops_t *o);
script_safe_clear_t script_safe_ctl_clear(script_safe_ctl_t *c, const script_safe_ops_t *o, int *nvs_err);
/** Supervisor path: latch, RTC commit marker, then enter. The caller restarts the device right afterwards. */
void script_safe_ctl_commit_reboot(script_safe_ctl_t *c, const script_safe_ops_t *o);
