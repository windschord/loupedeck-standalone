#include "script_safe.h"

bool script_safe_on_boot(script_safe_rtc_t *rtc, script_boot_kind_t kind)
{
    bool trusted = kind != SCRIPT_BOOT_COLD && rtc->magic == SCRIPT_SAFE_MAGIC;
    bool crashed = trusted && kind == SCRIPT_BOOT_CRASH && rtc->running;
    bool forced = trusted && rtc->force_safe;
    uint32_t crashes = trusted ? rtc->crashes : 0;
    rtc->magic = SCRIPT_SAFE_MAGIC;
    rtc->running = 0;
    rtc->force_safe = 0;
    rtc->crashes = crashes + (crashed ? 1u : 0u);
    return crashed || forced;
}

void script_safe_set_running(script_safe_rtc_t *rtc, bool running)
{
    rtc->running = running ? 1u : 0u;
}

void script_safe_force_next_boot(script_safe_rtc_t *rtc)
{
    rtc->magic = SCRIPT_SAFE_MAGIC;
    rtc->force_safe = 1;
}
