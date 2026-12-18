/*
 * Host test of the generation gates (script_gate.c): config / VM generation stamps on queued work, the MQTT
 * publish gate, the on_page snapshot and the script store quota.
 *
 * script_task.c itself (FreeRTOS queue / tasks) is not run on the host (see docs/TESTING.md); what is decided there is
 * decided by the pure functions tested here, and the surrounding ordering (who stamps when, who checks when) is
 * modelled below as small actors whose steps are interleaved in EVERY possible order (like the safe-mode tests in
 * host_hardening.c). Each model runs twice: with the pre-fix behaviour ("naive": no stamps, the page re-read when the
 * event is handled, publish to whatever broker is connected) to show that the interleaving reproduces the problem, and
 * with the fix, which must violate the invariant in no interleaving.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "script_gate.h"

static int g_fail;

static void expect(const char *what, int cond)
{
    if (!cond) {
        printf("FAIL: %s\n", what);
        g_fail++;
    } else {
        printf("ok:   %s\n", what);
    }
}

/* ---- every interleaving of actors with fixed step counts ---- */
#define MAX_ACTORS 5
#define MAX_STEPS  16
typedef void (*leaf_fn)(const int *sched, int total, void *ctx);

static void walk(const int *len, int nact, int *used, int *sched, int depth, int total, leaf_fn leaf, void *ctx, long *count)
{
    if (depth == total) {
        leaf(sched, total, ctx);
        (*count)++;
        return;
    }
    for (int a = 0; a < nact; a++) {
        if (used[a] < len[a]) {
            used[a]++;
            sched[depth] = a;
            walk(len, nact, used, sched, depth + 1, total, leaf, ctx, count);
            used[a]--;
        }
    }
}

static long interleavings(const int *len, int nact, leaf_fn leaf, void *ctx)
{
    int used[MAX_ACTORS] = { 0 }, sched[MAX_STEPS * MAX_ACTORS], total = 0;
    long count = 0;
    for (int a = 0; a < nact; a++) {
        total += len[a];
    }
    walk(len, nact, used, sched, 0, total, leaf, ctx, &count);
    return count;
}

/* ====================================================================================================================
 * 1. MQTT / config replacement, both directions.
 *
 * Config actor: replaces the config twice (generation +1; every config has its own broker, identified by its generation).
 * UI actor: after each replacement reads (uri, generation) under the config lock, then applies it to the MQTT client
 *           (client + "applied generation" change together, under the client lock). Boot state: config 1, broker 1.
 * Script item: accepted (stamped) at some time, dequeued (stale check), then publishes: up to 3 attempts, each one
 *           atomic (client lock). A refused attempt with verdict WAIT is retried, STALE ends it.
 * Violation: a message delivered to a broker of another config generation than the item's.
 * ================================================================================================================== */
typedef struct {
    bool naive;
    uint32_t cfg, broker, applied;
    uint32_t ui_snap[2];
    int ui_round;
    script_stamp_t stamp;
    bool accepted, alive, done, delivered;
    uint32_t delivered_to;
    int violations, deliveries, lost;
} mq_t;

static void mq_publish(mq_t *m)
{
    if (!m->alive || m->done) {
        return;
    }
    if (m->naive) {
        m->delivered = true;
        m->delivered_to = m->broker;
        m->done = true;
        return;
    }
    if (m->stamp.cfg == m->applied) {   /* actions_mqtt_publish_gen: checked and queued under the client lock */
        m->delivered = true;
        m->delivered_to = m->broker;
        m->done = true;
    } else if (script_mqtt_verdict(m->stamp.cfg, m->cfg) == SCRIPT_MQTT_STALE) {
        m->done = true;   /* refused for good */
    }                     /* WAIT: the next attempt retries */
}

static void mq_step(mq_t *m, int actor, int idx)
{
    switch (actor) {
    case 0:   /* config replacement */
        m->cfg = script_gen_next(m->cfg);
        break;
    case 1:   /* UI task: idx 0 = read (round 1), 1 = apply, 2 = read (round 2), 3 = apply */
        if (idx % 2 == 0) {
            m->ui_snap[idx / 2] = m->cfg;
        } else {
            m->broker = m->applied = m->ui_snap[idx / 2];
        }
        break;
    case 2:   /* script item */
        if (idx == 0) {
            m->stamp.cfg = m->cfg;
            m->stamp.vm = 1;
            m->accepted = true;
        } else if (idx == 1) {
            if (m->naive || script_stamp_check(m->stamp, m->cfg, 1) == SCRIPT_STAMP_FRESH) {
                m->alive = true;
            }
        } else {
            mq_publish(m);
        }
        break;
    }
}

typedef struct { bool naive; long cases, bad, delivered_cases, lost_cases; } mq_ctx_t;

static void mq_leaf(const int *sched, int total, void *c)
{
    mq_ctx_t *x = c;
    mq_t m = { .naive = x->naive, .cfg = 1, .broker = 1, .applied = 1 };
    int idx[3] = { 0, 0, 0 };
    for (int i = 0; i < total; i++) {
        mq_step(&m, sched[i], idx[sched[i]]++);
    }
    if (m.delivered && m.delivered_to != m.stamp.cfg) {
        x->bad++;
    }
    if (m.delivered) {
        x->delivered_cases++;
    } else {
        x->lost_cases++;
    }
    x->cases++;
}

static void test_mqtt_ordering(void)
{
    printf("-- MQTT publish vs config replacement (both directions), all interleavings\n");
    const int len[3] = { 2, 4, 5 };   /* config x2, UI (read, apply) x2, item: accept, dequeue, 3 publish attempts */
    mq_ctx_t naive = { .naive = true }, fixed = { .naive = false };
    long n1 = interleavings(len, 3, mq_leaf, &naive);
    long n2 = interleavings(len, 3, mq_leaf, &fixed);
    printf("      %ld interleavings; without stamps %ld deliver to a broker of another config, with stamps %ld\n", n2, naive.bad, fixed.bad);
    expect("pre-fix behaviour reproduces the race (a publish reaches the other config's broker in some interleavings)", n1 == n2 && naive.bad > 0);
    expect("with stamps no interleaving delivers a publish to a broker of another config generation", fixed.bad == 0);
    expect("the gate is not a blanket refusal: undisturbed interleavings still deliver", fixed.delivered_cases > 0);
}

static void test_mqtt_directions(void)
{
    printf("-- the two directions, replayed explicitly\n");
    {   /* new config's on_page (stamp 2) runs before the UI task switched the broker (applied 1) */
        uint32_t cfg = 2, applied = 1;
        script_stamp_t st = { 2, 1 };
        expect("direction 1: new-config item sees the old broker -> not delivered", st.cfg != applied);
        expect("direction 1: ... and the verdict is WAIT (the switch is still coming), not STALE", script_mqtt_verdict(st.cfg, cfg) == SCRIPT_MQTT_WAIT);
        applied = 2;
        expect("direction 1: after the switch it is delivered", st.cfg == applied);
    }
    {   /* old config's item (stamp 1) runs after the broker was switched (applied 2) */
        uint32_t cfg = 2, applied = 2;
        script_stamp_t st = { 1, 1 };
        expect("direction 2: old-config item sees the new broker -> not delivered", st.cfg != applied);
        expect("direction 2: ... and the verdict is STALE (never retried)", script_mqtt_verdict(st.cfg, cfg) == SCRIPT_MQTT_STALE);
        expect("direction 2: ... the item is also dropped when dequeued", script_stamp_check(st, cfg, 1) == SCRIPT_STAMP_STALE_CFG);
    }
}

/* ====================================================================================================================
 * 2. on_page snapshot. Config 1 has pages [A, B] (active A), config 2 has [X, Y] (active X).
 *
 * Switch actor: switches to page index 1 of the CURRENT config; the page name/index/generation are captured under the
 *               config lock and travel in the event.
 * Replace actor: installs config 2 (event carries config 2's active page).
 * Event loop: forwards up to two events to the script queue. Script task: handles up to two queued items.
 * Violation: on_page(name, index) reports a page that the event itself did not select; or a page of a config that was
 * already gone. Afterwards (queues drained) the script must have been told the page that is active in the end.
 * ================================================================================================================== */
typedef struct { uint32_t gen; int idx; const char *name; bool reload; } pg_snap_t;
typedef struct {
    bool naive;
    uint32_t cfg;
    int active;
    pg_snap_t ev_q[4]; int ev_n, ev_head;     /* config event queue (event loop) */
    pg_snap_t sc_q[4]; int sc_n, sc_head;     /* script queue (stamped with the snapshot's generation) */
    int told_idx; const char *told_name;      /* what the script knows (script task) */
    int notified_idx; const char *notified_name; /* pre-fix main.c: s_notified_* (event loop) */
    int bad_wrong_page, bad_gone_config;
    pg_snap_t last_ev_snap;
} pg_t;

static const char *const PAGES[3][2] = { { 0, 0 }, { "A", "B" }, { "X", "Y" } };

static pg_snap_t pg_cur(const pg_t *m, bool reload)
{
    return (pg_snap_t){ m->cfg, m->active, PAGES[m->cfg][m->active], reload };
}

static void pg_deliver(pg_t *m, pg_snap_t ev, const char *name, int idx, uint32_t gen_of_page)
{
    if (strcmp(name, ev.name) != 0 || idx != ev.idx) {
        m->bad_wrong_page++;   /* a page that this event did not select */
    }
    if (gen_of_page != m->cfg) {
        m->bad_gone_config++;  /* a page of a config that has been replaced */
    }
    m->told_idx = idx;
    m->told_name = name;
}

static void pg_step(pg_t *m, int actor)
{
    switch (actor) {
    case 0:   /* page switch to index 1 of the current config */
        m->active = 1;
        m->ev_q[m->ev_n++] = pg_cur(m, false);
        break;
    case 1:   /* config replacement */
        m->cfg = 2;
        m->active = 0;
        m->ev_q[m->ev_n++] = pg_cur(m, true);
        break;
    case 2: { /* event loop: on_config_event */
        if (m->ev_head >= m->ev_n) {
            break;
        }
        pg_snap_t e = m->ev_q[m->ev_head++];
        if (m->naive) {
            /* pre-fix: the page is re-read when the event is handled, and a replacement is de-duplicated here */
            pg_snap_t now = pg_cur(m, e.reload);
            now.reload = e.reload;
            if (!e.reload || now.idx != m->notified_idx || strcmp(now.name, m->notified_name) != 0) {
                now.gen = m->cfg;
                m->sc_q[m->sc_n++] = now;
                m->last_ev_snap = e;
            }
            m->notified_idx = now.idx;
            m->notified_name = now.name;
        } else {
            m->sc_q[m->sc_n++] = e;
        }
        break;
    }
    case 3: { /* script task */
        if (m->sc_head >= m->sc_n) {
            break;
        }
        pg_snap_t e = m->sc_q[m->sc_head++];
        if (m->naive) {
            /* what the event meant: the snapshot it was posted with (matched by queue position) */
            pg_snap_t meant = m->ev_q[m->sc_head - 1];
            pg_deliver(m, meant, e.name, e.idx, e.gen);
            break;
        }
        if (script_stamp_check((script_stamp_t){ e.gen, 1 }, m->cfg, 1) != SCRIPT_STAMP_FRESH) {
            break;   /* the config was replaced since: dropped, the replacement has its own event */
        }
        if (script_page_notify_needed(e.reload, true, m->told_name, m->told_idx, e.name, e.idx)) {
            pg_deliver(m, e, e.name, e.idx, e.gen);
        }
        break;
    }
    }
}

typedef struct { bool naive; long cases, wrong, gone, unsynced; } pg_ctx_t;

static void pg_leaf(const int *sched, int total, void *c)
{
    pg_ctx_t *x = c;
    pg_t m = { .naive = x->naive, .cfg = 1, .active = 0, .told_idx = 0, .told_name = "A", .notified_idx = 0, .notified_name = "A" };
    for (int i = 0; i < total; i++) {
        pg_step(&m, sched[i]);
    }
    for (int i = 0; i < 4; i++) {   /* drain: everything queued is handled eventually */
        pg_step(&m, 2);
        pg_step(&m, 3);
    }
    x->wrong += m.bad_wrong_page > 0;
    x->gone += m.bad_gone_config > 0;
    x->unsynced += (m.told_idx != m.active || strcmp(m.told_name, PAGES[m.cfg][m.active]) != 0);
    x->cases++;
}

static void test_page_snapshot(void)
{
    printf("-- on_page snapshot vs config replacement, all interleavings\n");
    const int len[4] = { 1, 1, 2, 2 };
    pg_ctx_t naive = { .naive = true }, fixed = { .naive = false };
    long n1 = interleavings(len, 4, pg_leaf, &naive);
    long n2 = interleavings(len, 4, pg_leaf, &fixed);
    printf("      %ld interleavings; pre-fix: %ld report a page the event did not select, %ld a page of a replaced config; fixed: %ld / %ld\n",
           n2, naive.wrong, naive.gone, fixed.wrong, fixed.gone);
    expect("pre-fix behaviour reproduces it (a successor page's on_page runs for the original switch)", n1 == n2 && naive.wrong > 0);
    expect("with snapshots no interleaving reports a page the event did not select", fixed.wrong == 0);
    expect("with snapshots no interleaving reports a page of an already replaced config", fixed.gone == 0);
    expect("with snapshots the script ends up told the page that is active (nothing is lost by dropping a stale event)", fixed.unsynced == 0);
}

static void test_page_notify(void)
{
    printf("-- script_page_notify_needed\n");
    expect("a switch always notifies, even to the page the script already knows", script_page_notify_needed(false, true, "A", 0, "A", 0));
    expect("a replacement that keeps the page does not notify", !script_page_notify_needed(true, true, "A", 0, "A", 0));
    expect("a replacement that renames the page notifies", script_page_notify_needed(true, true, "A", 0, "A2", 0));
    expect("a replacement that moves the index notifies", script_page_notify_needed(true, true, "A", 0, "A", 1));
    expect("a replacement notifies when the script was told nothing yet", script_page_notify_needed(true, false, "", 0, "A", 0));
}

/* ====================================================================================================================
 * 3. VM generation for queued work. Input producer accepts items (stamped with the VM generation); the script task
 * dequeues them FIFO; the VM is replaced by a reload, and lost (hard stop -> new generation) in between.
 * Violation: an item runs in a VM generation other than the one that accepted it.
 * ================================================================================================================== */
typedef struct {
    bool naive;
    uint32_t vm;
    script_stamp_t q[4]; int n, head;
    int ran, ran_foreign, dropped;
} vm_t;

static void vm_step(vm_t *m, int actor)
{
    switch (actor) {
    case 0:   /* input accepted (knob / button / script action) */
        m->q[m->n++] = (script_stamp_t){ 1, m->vm };
        break;
    case 1:   /* script task: reload (new VM) */
        m->vm = script_gen_next(m->vm);
        break;
    case 2:   /* the running VM is hard-stopped and discarded: new generation */
        m->vm = script_gen_next(m->vm);
        break;
    case 3: { /* script task: dequeue + run */
        if (m->head >= m->n) {
            break;
        }
        script_stamp_t s = m->q[m->head++];
        if (!m->naive && script_stamp_check(s, 1, m->vm) != SCRIPT_STAMP_FRESH) {
            m->dropped++;
            break;
        }
        m->ran++;
        if (s.vm != m->vm) {
            m->ran_foreign++;   /* a successor VM's function ran on an item that an older VM accepted */
        }
        break;
    }
    }
}

typedef struct { bool naive; long cases, bad, dropped_cases; } vm_ctx_t;

static void vm_leaf(const int *sched, int total, void *c)
{
    vm_ctx_t *x = c;
    vm_t m = { .naive = x->naive, .vm = 1 };
    for (int i = 0; i < total; i++) {
        vm_step(&m, sched[i]);
    }
    x->bad += m.ran_foreign > 0;
    x->dropped_cases += m.dropped > 0;
    x->cases++;
}

static void test_vm_generation(void)
{
    printf("-- queued work vs VM generation, all interleavings\n");
    const int len[4] = { 2, 1, 1, 3 };
    vm_ctx_t naive = { .naive = true }, fixed = { .naive = false };
    long n1 = interleavings(len, 4, vm_leaf, &naive);
    long n2 = interleavings(len, 4, vm_leaf, &fixed);
    printf("      %ld interleavings; pre-fix: %ld run an old VM's item in a successor, fixed: %ld\n", n2, naive.bad, fixed.bad);
    expect("pre-fix behaviour reproduces it (a successor VM runs the old VM's queued input)", n1 == n2 && naive.bad > 0);
    expect("with VM stamps no interleaving runs an item in another VM generation", fixed.bad == 0);
    expect("stale items are actually dropped (the check is not vacuous)", fixed.dropped_cases > 0);
}

/* ---- the pure functions, table-driven ---- */
static void test_stamps(void)
{
    printf("-- script_stamp_check / script_gen_next / script_mqtt_verdict\n");
    expect("matching stamps are fresh", script_stamp_check((script_stamp_t){ 3, 7 }, 3, 7) == SCRIPT_STAMP_FRESH);
    expect("another VM generation is stale (VM wins when both differ)", script_stamp_check((script_stamp_t){ 3, 7 }, 4, 8) == SCRIPT_STAMP_STALE_VM);
    expect("another config generation is stale", script_stamp_check((script_stamp_t){ 3, 7 }, 4, 7) == SCRIPT_STAMP_STALE_CFG);
    expect("an unknown config generation (0) never matches", script_stamp_check((script_stamp_t){ 0, 7 }, 0, 7) == SCRIPT_STAMP_STALE_CFG);
    expect("generations skip 0 when they wrap", script_gen_next(0xFFFFFFFFu) == 1 && script_gen_next(0) == 1 && script_gen_next(5) == 6);
    expect("verdict: current config -> wait for the broker switch", script_mqtt_verdict(4, 4) == SCRIPT_MQTT_WAIT);
    expect("verdict: replaced config -> stale", script_mqtt_verdict(3, 4) == SCRIPT_MQTT_STALE);
    expect("verdict: no generation -> stale (fail closed)", script_mqtt_verdict(0, 0) == SCRIPT_MQTT_STALE);
}

/* ====================================================================================================================
 * 4. Script store quota (LittleFS shared with config.json / icons / fonts)
 * ================================================================================================================== */
static void test_quota(void)
{
    printf("-- script store quota\n");
    const uint64_t plenty = 4u * 1024 * 1024;
    const uint64_t need = SCRIPT_FS_RESERVE + SCRIPT_FS_SLACK;
    expect("an ordinary write is allowed", script_quota_check(1000, 2, 4000, true, plenty) == SCRIPT_QUOTA_OK);
    expect("the 16th file is allowed", script_quota_check(1000, SCRIPT_STORE_MAX_FILES - 1, 100, true, plenty) == SCRIPT_QUOTA_OK);
    expect("the 17th file is refused", script_quota_check(1000, SCRIPT_STORE_MAX_FILES, 100, true, plenty) == SCRIPT_QUOTA_FILES);
    expect("exactly the total limit is allowed", script_quota_check(SCRIPT_STORE_MAX_TOTAL - 100, 3, 100, true, plenty) == SCRIPT_QUOTA_OK);
    expect("one byte over the total limit is refused", script_quota_check(SCRIPT_STORE_MAX_TOTAL - 100, 3, 101, true, plenty) == SCRIPT_QUOTA_TOTAL);
    expect("others already over the limit: refused, no unsigned wrap", script_quota_check(SCRIPT_STORE_MAX_TOTAL + 1, 3, 0, true, plenty) == SCRIPT_QUOTA_TOTAL);
    expect("free space exactly covering file + slack + reserve is allowed", script_quota_check(0, 0, 1000, true, 1000 + need) == SCRIPT_QUOTA_OK);
    expect("one byte less free space eats into the configuration's reserve", script_quota_check(0, 0, 1000, true, 1000 + need - 1) == SCRIPT_QUOTA_FLASH);
    expect("unknown free space is refused (fail closed)", script_quota_check(0, 0, 10, false, plenty) == SCRIPT_QUOTA_FLASH);
    expect("a replacement that shrinks the total is allowed even when others fill the quota", script_quota_check(SCRIPT_STORE_MAX_TOTAL - 10, 5, 10, true, plenty) == SCRIPT_QUOTA_OK);
    expect("the per-file limit alone cannot exhaust the partition: 16 x 32KB would, the total limit stops it",
           (uint64_t)SCRIPT_STORE_MAX_FILES * 32 * 1024 > SCRIPT_STORE_MAX_TOTAL && SCRIPT_STORE_MAX_TOTAL + need < 4u * 1024 * 1024);
}

int main(void)
{
    test_stamps();
    test_mqtt_ordering();
    test_mqtt_directions();
    test_page_snapshot();
    test_page_notify();
    test_vm_generation();
    test_quota();
    printf(g_fail ? "FAILED (%d)\n" : "ALL PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
