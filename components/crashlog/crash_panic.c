/*
 * Runs inside the panic handler: no locks, no heap, no logging. Copies what the next boot needs into RTC memory and hands
 * over to ESP-IDF (console output, restart). If this code faults itself, the nested panic skips it.
 */
#include <string.h>
#include "esp_memory_utils.h"
#include "esp_private/panic_internal.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "riscv/rvruntime-frames.h"
#include "crash_priv.h"

_Static_assert(sizeof(RvExcFrame) >= CRASH_REGS * 4, "RvExcFrame");
_Static_assert(offsetof(RvExcFrame, mepc) == 0 && offsetof(RvExcFrame, mcause) == 34 * 4 && offsetof(RvExcFrame, mtval) == 35 * 4,
               "crash_report.c names the registers by position");

void __real_esp_panic_handler(panic_info_t *info);
void __wrap_esp_panic_handler(panic_info_t *info);

static void capture(const panic_info_t *info)
{
    crash_ctx_t *c = &crash_rtc;
    if (c->magic != CRASH_MAGIC) {
        return;     /* before crashlog_boot() */
    }
    c->panic_valid = 0;
    c->stack_words = 0;
    c->s.core = (uint8_t)info->core;
    memcpy(c->regs, info->frame, sizeof(c->regs));
    crash_str(c->s.detail, g_panic_abort ? g_panic_abort_details : info->reason, sizeof(c->s.detail));
    c->panic_valid = 1;     /* from here on every step only adds detail */

    const uint32_t *sp = (const uint32_t *)(((const RvExcFrame *)info->frame)->sp & ~3);
    c->stack_addr = (uint32_t)sp;
    for (uint32_t i = 0; i < CRASH_STACK_WORDS && esp_ptr_in_dram(&sp[i]); i++) {
        c->stack[i] = sp[i];
        c->stack_words = i + 1;
    }
    TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(info->core);
    c->s.task[0] = 0;
    if (t && esp_ptr_byte_accessible(t)) {
        crash_str(c->s.task, pcTaskGetName(t), sizeof(c->s.task));
    }
}

/* REQ-0030 */
void __wrap_esp_panic_handler(panic_info_t *info)
{
    static bool s_entered;
    if (!s_entered) {
        s_entered = true;
        if (info->frame) {
            capture(info);
        }
    }
    __real_esp_panic_handler(info);
}
