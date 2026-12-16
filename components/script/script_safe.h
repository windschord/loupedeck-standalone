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
