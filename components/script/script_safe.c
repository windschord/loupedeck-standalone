#include <string.h>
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

uint32_t script_rl_request(script_rl_t *rl)
{
    if (++rl->req_gen == 0) {
        rl->req_gen = 1;
    }
    return rl->req_gen;
}

bool script_rl_should_run(const script_rl_t *rl, uint32_t gen)
{
    return gen == 0 || (int32_t)(gen - rl->cancelled) > 0;
}

bool script_rl_publish(script_rl_t *rl, uint32_t gen)
{
    if (gen == 0) {
        return false;
    }
    rl->done_gen = gen;
    return true;
}

bool script_rl_is_done(const script_rl_t *rl, uint32_t gen) { return gen != 0 && rl->done_gen == gen; }

void script_rl_cancel(script_rl_t *rl, uint32_t gen) { rl->cancelled = gen; }

/* FNV-1a over the whole name (the name may be longer than the display buffer). */
static uint32_t name_hash(const char *s)
{
    uint32_t h = 2166136261u;
    for (; s && *s; s++) {
        h = (h ^ (uint8_t)*s) * 16777619u;
    }
    return h;
}

int script_streak_abort(script_streak_t *st, const char *what)
{
    strncpy(st->what, what ? what : "", sizeof(st->what) - 1);
    st->what[sizeof(st->what) - 1] = 0;
    st->what_hash = name_hash(what);
    return ++st->count;
}

void script_streak_ok(script_streak_t *st, const char *what)
{
    if (st->count && st->what_hash == name_hash(what)) {
        st->count = 0;
        st->what[0] = 0;
        st->what_hash = 0;
    }
}
