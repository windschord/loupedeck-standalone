/*
 * Runs inside the panic handler: no locks, no heap, no logging. Copies what the next boot needs into RTC memory and hands
 * over to ESP-IDF (console output, restart). If this code faults itself, the nested panic skips it. Like ESP-IDF's own
 * handler it is in RAM and touches flash (strings) only after everything else is saved: the flash may be what is broken.
 */
#include <string.h>
#include "esp_attr.h"
#include "esp_memory_utils.h"
#include "esp_private/panic_internal.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_private/freertos_debug.h"
#include "esp_rom_sys.h"
#include "riscv/rvruntime-frames.h"
#include "crash_priv.h"

_Static_assert(sizeof(RvExcFrame) >= CRASH_REGS * 4, "RvExcFrame");
_Static_assert(offsetof(RvExcFrame, mepc) == 0 && offsetof(RvExcFrame, mcause) == 34 * 4 && offsetof(RvExcFrame, mtval) == 35 * 4,
               "crash_report.c names the registers by position");

void __real_esp_panic_handler(panic_info_t *info);
void __wrap_esp_panic_handler(panic_info_t *info);

/* crash_str() is in flash */
static inline __attribute__((always_inline)) void copy_str(char *dst, const char *src, size_t n)
{
    size_t i = 0;
    for (; src && src[i] && i + 1 < n; i++) {
        dst[i] = src[i] < 0x20 || src[i] == 0x7f ? '?' : src[i];
    }
    dst[i] = 0;
}

static inline __attribute__((always_inline)) void copy_stack(crash_ctx_t *c, uint32_t sp)
{
    const uint32_t *p = (const uint32_t *)(sp & ~3u);
    c->stack_addr = (uint32_t)p;
    c->stack_words = 0;
    for (uint32_t i = 0; i < CRASH_STACK_WORDS && esp_ptr_in_dram(&p[i]); i++) {
        c->stack[i] = p[i];
        c->stack_words = i + 1;
    }
}

static inline __attribute__((always_inline)) void copy_task_name(char *dst, size_t n, int core)
{
    TaskHandle_t t = core >= 0 && core < portNUM_PROCESSORS ? xTaskGetCurrentTaskHandleForCore(core) : NULL;   /* -1: cache error */
    if (t && esp_ptr_byte_accessible(t)) {
        copy_str(dst, pcTaskGetName(t), n);
    }
}

static IRAM_ATTR void capture(const panic_info_t *info)
{
    const char *why = g_panic_abort ? g_panic_abort_details : info->reason;
    if (!crash_collect) {       /* booting: crash_rtc may hold a crash that is not on the card yet */
        crash_early_t *e = &crash_early;
        e->magic = 0;
        e->core = (uint32_t)info->core;
        memcpy(e->regs, info->frame, sizeof(e->regs));
        e->detail[0] = 0;
        e->task[0] = 0;
        e->magic = CRASH_EARLY_MAGIC;   /* from here on every step only adds detail */
        copy_task_name(e->task, sizeof(e->task), info->core);
        copy_str(e->detail, why, sizeof(e->detail));
        return;
    }
    crash_ctx_t *c = &crash_rtc;
    c->panic_valid = 0;
    c->s.kind = CRASH_PANIC;
    c->s.core = (uint8_t)info->core;
    c->s.detail[0] = 0;
    c->s.task[0] = 0;
    memcpy(c->regs, info->frame, sizeof(c->regs));
    c->stack_words = 0;
    c->panic_valid = 1;
    copy_stack(c, c->regs[2]);
    copy_task_name(c->s.task, sizeof(c->s.task), info->core);
    copy_str(c->s.detail, why, sizeof(c->s.detail));
}

/* REQ-0030 */
void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t *info)
{
    static DRAM_ATTR bool s_entered;
    if (!s_entered) {
        s_entered = true;
        if (info->frame) {
            capture(info);
        }
    }
    __real_esp_panic_handler(info);
}

/* An ordinary function. The registers of a task that is not running are at the top of its stack; one that runs on the other
 * core first has to stop. So it is suspended for that moment, and resumed: it may hold a lock that the restart needs. */
void crash_snapshot(crash_ctx_t *c, struct tskTaskControlBlock *task)
{
    c->panic_valid = 0;
    if (task == xTaskGetCurrentTaskHandle()) {
        return;
    }
    const bool suspended = eTaskGetState(task) != eSuspended;
    if (suspended) {
        vTaskSuspend(task);     /* also if it does not run now: the other core could pick it up meanwhile */
    }
    for (int core = 0; core < portNUM_PROCESSORS; core++) {
        for (int i = 0; i < 200 && xTaskGetCurrentTaskHandleForCore(core) == task; i++) {
            c->s.core = (uint8_t)core;
            esp_rom_delay_us(10);
        }
        if (xTaskGetCurrentTaskHandleForCore(core) == task) {   /* interrupts are off there: no saved registers */
            if (suspended) {
                vTaskResume(task);
            }
            return;
        }
    }
    TaskSnapshot_t snap;
    if (vTaskGetSnapshot(task, &snap) == pdTRUE && esp_ptr_in_dram(snap.pxTopOfStack)) {
        const uint32_t frame = (uint32_t)snap.pxTopOfStack;
        memcpy(c->regs, (const void *)frame, sizeof(c->regs));
        c->regs[2] = frame + RV_STK_FRMSZ;
        c->regs[3] = c->regs[34] = c->regs[35] = 0;     /* gp, mcause, mtval: only saved for an exception */
        copy_stack(c, c->regs[2]);
        copy_str(c->s.task, pcTaskGetName(task), sizeof(c->s.task));
        c->panic_valid = 1;
    }
    if (suspended) {
        vTaskResume(task);
    }
}
