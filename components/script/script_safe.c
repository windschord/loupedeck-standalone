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

/* The streak is matched by the FULL name (no hash: a 32-bit hash collides for distinct names). Names are bounded at
 * SCRIPT_FN_NAME_MAX by act_validate(); anything longer (cannot happen through validation) is stored truncated and can
 * never be matched by script_streak_ok(), i.e. it fails towards keeping the streak (the safe direction). */
int script_streak_abort(script_streak_t *st, const char *what)
{
    strncpy(st->what, what ? what : "", sizeof(st->what) - 1);
    st->what[sizeof(st->what) - 1] = 0;
    return ++st->count;
}

void script_streak_ok(script_streak_t *st, const char *what)
{
    if (!what || strlen(what) > SCRIPT_FN_NAME_MAX) {
        return;
    }
    if (st->count && !strcmp(st->what, what)) {
        st->count = 0;
        st->what[0] = 0;
    }
}

void script_latch_set(script_latch_t *l) { __atomic_store_n(&l->pending, 1u, __ATOMIC_SEQ_CST); }
bool script_latch_is_set(const script_latch_t *l) { return __atomic_load_n(&l->pending, __ATOMIC_SEQ_CST) != 0; }
bool script_safe_clear_allowed(const script_latch_t *l) { return !script_latch_is_set(l); }
