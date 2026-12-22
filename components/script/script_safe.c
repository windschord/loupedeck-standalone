#include <string.h>
#include "script_safe.h"

/* REQ-0016: boot into safe mode after a crash while a script ran */
bool script_safe_on_boot(script_safe_rtc_t *rtc, script_boot_kind_t kind)
{
    bool trusted = kind != SCRIPT_BOOT_COLD && rtc->magic == SCRIPT_SAFE_MAGIC;
    bool crashed = trusted && kind == SCRIPT_BOOT_CRASH && rtc->running;
    bool forced = trusted && (rtc->force_safe || rtc->commit_safe);
    uint32_t crashes = trusted ? rtc->crashes : 0;
    rtc->magic = SCRIPT_SAFE_MAGIC;
    rtc->running = 0;
    rtc->force_safe = 0;
    rtc->commit_safe = 0;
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

void script_safe_commit_next_boot(script_safe_rtc_t *rtc)
{
    rtc->magic = SCRIPT_SAFE_MAGIC;
    rtc->commit_safe = 1;
}

void script_safe_carry_over(script_safe_rtc_t *rtc, script_boot_kind_t kind)
{
    if (kind == SCRIPT_BOOT_CRASH && rtc->magic == SCRIPT_SAFE_MAGIC && rtc->running) {
        rtc->force_safe = 1;
    }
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

/* ---- enter / clear ordering: see the protocol and the consistency argument in script_safe.h ---- */
#define LD(p) __atomic_load_n(&(p), __ATOMIC_SEQ_CST)
#define STEP(o, s) do { if ((o)->step) { (o)->step((o)->ctx, (s)); } } while (0)

static void assert_all(const script_safe_ops_t *o)
{
    o->ram_set(o->ctx, true);
    if (o->nvs_set(o->ctx, true) != 0) {
        o->rtc_force(o->ctx, true);
    }
}

uint32_t script_safe_ctl_word(const script_safe_ctl_t *c) { return LD(c->w); }

void script_safe_ctl_enter(script_safe_ctl_t *c, const script_safe_ops_t *o)
{
    __atomic_fetch_add(&c->w, SCRIPT_SAFE_W_ENTER, __ATOMIC_SEQ_CST);   /* gen++ and active++ in ONE step, before any write */
    STEP(o, SCRIPT_SAFE_STEP_ENTER_BUMPED);
    bool locked = o->lock(o->ctx);   /* not obtainable in time: write lock-free, the reboot path is never blocked */
    STEP(o, SCRIPT_SAFE_STEP_ENTER_LOCKED);
    if (o->nvs_set(o->ctx, true) != 0) {
        o->rtc_force(o->ctx, true);
    }
    STEP(o, SCRIPT_SAFE_STEP_ENTER_NVS);
    o->ram_set(o->ctx, true);
    if (locked) {
        o->unlock(o->ctx);
    }
    STEP(o, SCRIPT_SAFE_STEP_ENTER_WRITTEN);
    __atomic_fetch_sub(&c->w, 1u, __ATOMIC_SEQ_CST);   /* active--, after every write */
    STEP(o, SCRIPT_SAFE_STEP_ENTER_DONE);
}

void script_safe_ctl_commit_reboot(script_safe_ctl_t *c, const script_safe_ops_t *o)
{
    script_latch_set(&c->latch);                       /* before anything else */
    STEP(o, SCRIPT_SAFE_STEP_COMMIT_LATCHED);
    if (o->rtc_commit) {
        o->rtc_commit(o->ctx);                         /* survives the restart; a clear never erases it */
    }
    STEP(o, SCRIPT_SAFE_STEP_COMMIT_MARKED);
    script_safe_ctl_enter(c, o);
}

script_safe_clear_t script_safe_ctl_clear(script_safe_ctl_t *c, const script_safe_ops_t *o, int *nvs_err)
{
    uint32_t s = LD(c->w);   /* FIRST: gen and active in one read */
    STEP(o, SCRIPT_SAFE_STEP_CLEAR_SNAPSHOT);
    if (!script_safe_clear_allowed(&c->latch)) {
        return SCRIPT_CLEAR_REBOOT;
    }
    if (SCRIPT_SAFE_ACTIVE(s) != 0) {
        return SCRIPT_CLEAR_REFUSED;
    }
    STEP(o, SCRIPT_SAFE_STEP_CLEAR_CHECKED);
    if (!o->lock(o->ctx)) {
        return SCRIPT_CLEAR_BUSY;
    }
    STEP(o, SCRIPT_SAFE_STEP_CLEAR_LOCKED);
    int e = o->nvs_set(o->ctx, false);
    if (e != 0) {
        o->unlock(o->ctx);
        if (nvs_err) {
            *nvs_err = e;
        }
        return SCRIPT_CLEAR_NVS;
    }
    STEP(o, SCRIPT_SAFE_STEP_CLEAR_NVS);
    o->ram_set(o->ctx, false);
    o->rtc_force(o->ctx, false);
    STEP(o, SCRIPT_SAFE_STEP_CLEAR_RAM);
    /* after every write; the word first, the latch LAST */
    bool raced = LD(c->w) != s;
    bool latched = !script_safe_clear_allowed(&c->latch);
    if (raced || latched) {
        assert_all(o);
        o->rtc_force(o->ctx, true);
        o->unlock(o->ctx);
        return latched ? SCRIPT_CLEAR_REBOOT : SCRIPT_CLEAR_RACED;
    }
    o->unlock(o->ctx);
    return SCRIPT_CLEAR_OK;
}
