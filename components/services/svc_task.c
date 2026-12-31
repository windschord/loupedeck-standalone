/*
 * Dial runtime: one task owns every "dial" (knob config {"type":"service_dial",...}). The USB / event-loop task only appends
 * input events (page, knob, rotation ticks or a press; consecutive rotations of the same page+knob are summed) to a small
 * queue and wakes this task (never blocks); the order of presses and rotations is kept. This task runs the state machine of
 * svc_core.c (rotation is coalesced or moves a candidate; a press commits the candidate, changes the mode or, on a dial with
 * one mode, runs the knob's own "press" action), calls the service hooks (blocking HTTPS) and draws the result on the knob's
 * side screen through the config overlay.
 * State is per (page, knob) and runtime only: nothing is written to flash.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "actions.h"
#include "config.h"
#include "services_internal.h"

static const char *TAG = "svc_task";

#define KNOBS         7            /* hardware ids 1..6 (index 0 unused) */
#define IO_WAIT_MS    15000
#define ENTER_WAIT_MS 3000
#define ERR_SHOW_MS   3000

typedef struct {
    bool bound;
    uint32_t sig;
    uint32_t gen;                  /* config_generation() at which sig was last verified against the config */
    bool stale;                    /* a hook found the config replaced under this binding: dropped by the task loop */
    const svc_service_t *svc;
    cJSON *cfg;
    const svc_mode_t *modes[SVC_DIAL_MAX_MODES];
    const cJSON *mcfg[SVC_DIAL_MAX_MODES];
    svc_dial_t st;
    int page, knob;
    int failed;                    /* what the last hook that failed returned, 0 = none: show "ERR" until err_until */
    uint64_t err_until;
} dial_t;

_Static_assert(CONFIG_MAX_PAGES <= SVC_DIAL_MAX_PAGES && KNOBS <= 8, "SVC_DIAL_KEY must stay unique per page and knob");
static dial_t s_dials[CONFIG_MAX_PAGES][KNOBS];
static uint32_t s_cfg_dirty;
static uint32_t s_show_dirty;      /* services_dial_redraw(): show every bound dial of the active page again */
static uint32_t s_seen_gen;
static TaskHandle_t s_task;

/* 64-bit monotonic milliseconds (a 32-bit counter would wrap after 49 days and break the due() comparisons). */
static uint64_t now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

/* Input queue (event-loop task -> dial task), svc_core.c. */
static svc_inq_t s_inq;
static portMUX_TYPE s_inq_mux = portMUX_INITIALIZER_UNLOCKED;

static bool inq_push(int page, int knob, bool press, int delta)
{
    uint64_t now = now_ms();
    uint32_t gen = config_generation();
    portENTER_CRITICAL(&s_inq_mux);
    bool ok = svc_inq_push(&s_inq, page, knob, press, delta, now, gen);
    portEXIT_CRITICAL(&s_inq_mux);
    return ok;
}

static bool inq_pop(svc_inq_evt_t *out)
{
    portENTER_CRITICAL(&s_inq_mux);
    bool ok = svc_inq_pop(&s_inq, out);
    portEXIT_CRITICAL(&s_inq_mux);
    return ok;
}

static void inq_drop_presses(int page, int knob)
{
    portENTER_CRITICAL(&s_inq_mux);
    svc_inq_drop_presses(&s_inq, page, knob);
    portEXIT_CRITICAL(&s_inq_mux);
}

/* ---------------------------------------------------------------- side screen */

static uint32_t fnv(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) {
        h = (h ^ (uint8_t)*s) * 16777619u;
    }
    return h;
}

/* The pictures beside the texts of the active page's dials: written by this task, read by the UI task when it draws. */
typedef struct {
    int page;                      /* -1 = nothing */
    const svc_service_t *svc;
    uint32_t gen;                  /* the account that the picture belongs to */
    bool choosing, art, name, tag, blocked;
    const char *builtin;           /* svc_mode_t.builtin of the current mode */
    char url[SVC_IMG_URL_MAX];
    svc_read_t run;                /* see services_side_name(); until: services_dial_reading() */
} side_t;
static side_t s_side[KNOBS];
static SemaphoreHandle_t s_side_mx;
static StaticSemaphore_t s_side_mx_buf;

/* gen: services_link_gen() from before the service filled v. */
static void side_set(const dial_t *d, const svc_view_t *v, bool choosing, bool blocked, uint32_t gen)
{
    const bool active = d->page == config_active_page();
    xSemaphoreTake(s_side_mx, portMAX_DELAY);
    side_t *o = &s_side[d->knob];
    if (!active) {   /* shown again when its page is */
        if (o->page == d->page) {
            o->page = -1;   /* not what it was any more */
        }
        xSemaphoreGive(s_side_mx);
        return;
    }
    o->page = d->page;
    o->svc = d->svc;
    o->gen = gen;
    o->builtin = d->modes[d->st.cur]->builtin;
    o->choosing = choosing;
    o->blocked = blocked;
    o->art = v->art;
    o->name = v->name;
    o->tag = v->art && !choosing && d->st.n > 1;
    strlcpy(o->url, o->art ? v->art_url : "", sizeof(o->url));
    svc_read_show(&o->run, (choosing || v->playing) && !v->has_value ? v->text : "", choosing);
    xSemaphoreGive(s_side_mx);
}

static void side_clear(int page, int knob)
{
    xSemaphoreTake(s_side_mx, portMAX_DELAY);
    if (s_side[knob].page == page) {
        s_side[knob].page = -1;
    }
    xSemaphoreGive(s_side_mx);
}

void services_fit_art(const uint16_t *face, uint16_t *out, int size, uint16_t bg565)
{
    if (svc_img_fit_rgb565(face, SVC_FACE_W, SVC_FACE_H, out, size, size)) {
        svc_img_round_rgb565(out, size, size, SVC_ART_RADIUS, bg565);
    }
}

bool services_side_name(int knob, char *run, size_t cap, bool *candidate)
{
    run[0] = 0;
    *candidate = false;
    if (knob < 1 || knob >= KNOBS || !s_side_mx) {
        return false;
    }
    bool name = false;
    xSemaphoreTake(s_side_mx, portMAX_DELAY);
    if (s_side[knob].page >= 0 && s_side[knob].page == config_active_page()) {
        name = s_side[knob].name;
        *candidate = s_side[knob].choosing;
        strlcpy(run, s_side[knob].run.text, cap);
    }
    xSemaphoreGive(s_side_mx);
    return name;
}

const char *services_side_icon(int knob)
{
    if (knob < 1 || knob >= KNOBS || !s_side_mx) {
        return NULL;
    }
    xSemaphoreTake(s_side_mx, portMAX_DELAY);
    const char *icon = s_side[knob].page >= 0 && s_side[knob].page == config_active_page() ? s_side[knob].builtin : NULL;
    xSemaphoreGive(s_side_mx);
    return icon;
}

bool services_side_blocked(int knob)
{
    if (knob < 1 || knob >= KNOBS || !s_side_mx) {
        return false;
    }
    xSemaphoreTake(s_side_mx, portMAX_DELAY);
    const bool blocked = s_side[knob].page >= 0 && s_side[knob].page == config_active_page() && s_side[knob].blocked;
    xSemaphoreGive(s_side_mx);
    return blocked;
}

bool services_side_face(int knob, uint16_t bg565, uint16_t *work, uint16_t *img, svc_side_face_t *out)
{
    memset(out, 0, sizeof(*out));
    if (knob < 1 || knob >= KNOBS || !s_side_mx) {
        return false;
    }
    xSemaphoreTake(s_side_mx, portMAX_DELAY);
    const side_t o = s_side[knob];
    xSemaphoreGive(s_side_mx);
    const bool here = o.page >= 0 && o.page == config_active_page();
    if (!here || !o.choosing || !o.art || !svc_img_url_ok(o.url)) {   /* waits for no picture */
        svc_image_chosen(knob);
    }
    if (!here || !(o.choosing || o.art)) {
        return false;
    }
    out->choosing = o.choosing;
    out->art = o.art;
    out->tag = o.tag;
    if (o.art && o.url[0] && o.gen == services_link_gen(o.svc)) {   /* else: linked anew, and this dial was not looked at since */
        out->has_image = (o.choosing ? svc_image_get_choosing(o.url, work, knob) : svc_image_get(o.url, work));
        out->sig = fnv(o.url);
    }
    if (out->has_image) {
        services_fit_art(work, img, SVC_SIDE_ART, bg565);
    }
    return true;
}

void services_dial_reading(int knob, const char *run, uint32_t ms)
{
    if (knob < 1 || knob >= KNOBS || !s_side_mx || !s_task) {
        return;
    }
    xSemaphoreTake(s_side_mx, portMAX_DELAY);
    const bool fresh = s_side[knob].choosing && svc_read_start(&s_side[knob].run, run, ms, now_ms());
    xSemaphoreGive(s_side_mx);
    if (fresh) {
        xTaskNotifyGive(s_task);
    }
}

/* Nothing to show: what the knob is for. A label under a built-in icon is drawn by render_side(). */
static void view_idle(const dial_t *d, svc_view_t *v)
{
    config_knob_disp_t c;
    config_get_knob_display(d->page, d->knob, &c);
    const bool own = c.base_label[0] != 0;
    strlcpy(v->text, !own ? v->idle : config_icon_builtin(c.icon) ? "--" : c.base_label, sizeof(v->text));
    v->name = own;
}

static void show(dial_t *d)
{
    svc_view_t v;
    memset(&v, 0, sizeof(v));
    const uint32_t gen = services_link_gen(d->svc);
    const svc_mode_t *m = d->modes[d->st.cur];
    bool err = !d->st.loading && d->failed && now_ms() < d->err_until;
    if (!err) {
        d->failed = 0;
    }
    /* The service records the identity of the candidate it displays inside dial_view(), and apply uses it. While ERR hides a candidate that
     * could not be chosen, nothing new is recorded: the next press tries the same one again, whatever became of the list meanwhile. */
    if (!(err && d->st.cand_pending)) {
        d->svc->dial_view(d->svc, SVC_DIAL_KEY(d->page, d->knob), m, d->mcfg[d->st.cur], d->st.cand_pending ? d->st.cand : -1,
                          d->st.acc + d->st.inflight, &v);
    }
    const char *why = d->st.loading || (d->st.cand_pending && !err) || !d->svc->dial_blocked ? NULL : d->svc->dial_blocked(d->svc, m, d->failed);
    if (err || d->st.loading || why) {
        memset(&v, 0, sizeof(v));
        strlcpy(v.text, why ? why : err ? "ERR" : "Wait", sizeof(v.text));
    } else if (v.idle) {
        view_idle(d, &v);
    }
    /* Head line = the mode's symbol (never tofu); the Japanese label is only for the Web UI. Error: warning symbol. A candidate that
     * was not chosen yet: the play symbol (press = go). */
    const char *head = err ? SVC_SYM_WARNING : d->st.cand_pending ? SVC_SYM_PLAY : (m->icon && m->icon[0] ? m->icon : m->label);
    char label[64];
    svc_dial_label(label, sizeof(label), head, v.text);
    side_set(d, &v, d->st.cand_pending && !err, why != NULL, gen);
    esp_err_t e = config_overlay_knob_show(d->page, d->knob, label, v.has_value, v.value, v.vmin, v.vmax);
    if (e == ESP_ERR_INVALID_ARG && v.has_value) {   /* a bad value range must not blank the screen */
        e = config_overlay_knob_show(d->page, d->knob, label, false, 0, 0, 0);
    }
    if (e == ESP_OK) {
        config_request_redraw();   /* queue full: the next change redraws */
    }
}

/* ---------------------------------------------------------------- state machine callbacks (ctx = dial_t) */

static void mark_failed(dial_t *d, int rc)
{
    if (rc != 0) {
        d->failed = rc;
        d->err_until = now_ms() + ERR_SHOW_MS;
    }
}

static uint32_t cfg_sig(const cJSON *cfg);

/* Last check before a hook runs (io lock already held, so the wait for it cannot make the check stale): the binding must still
 * match the config. Same generation = no swap since it was verified; otherwise compare the dial config itself. A stale binding
 * (config replaced, the reload event possibly not yet handled or lost) is marked and the hook is skipped. */
static bool dial_current_ok(dial_t *d)
{
    uint32_t gen = config_generation();
    if (d->stale) {
        return false;
    }
    if (gen == d->gen) {
        return true;
    }
    cJSON *cfg = config_dup_knob_dial(d->page, d->knob);
    bool same = cfg && cfg_sig(cfg) == d->sig;
    cJSON_Delete(cfg);
    if (same) {
        d->gen = gen;
    } else {
        d->stale = true;
    }
    return same;
}

static void cb_enter(void *ctx, int mode)
{
    dial_t *d = ctx;
    d->failed = 0;
    if (!services_network_ready()) {
        return;   /* no IP yet: no request, no error; on_ip_event rebinds the dials once the network is up */
    }
    if (svc_io_lock(d->svc, ENTER_WAIT_MS) != ESP_OK) {
        mark_failed(d, -1);   /* the mode was not initialised: say so instead of showing it as ready */
        return;
    }
    if (!dial_current_ok(d)) {
        svc_io_unlock(d->svc);
        return;   /* stale binding: no request */
    }
    mark_failed(d, d->svc->dial_enter(d->svc, SVC_DIAL_KEY(d->page, d->knob), d->modes[mode], d->mcfg[mode]));
    svc_io_unlock(d->svc);
}

static void cb_step(void *ctx, int mode, int net)
{
    dial_t *d = ctx;
    if (svc_io_lock(d->svc, IO_WAIT_MS) != ESP_OK) {
        mark_failed(d, -1);
        return;
    }
    if (!dial_current_ok(d)) {
        svc_io_unlock(d->svc);
        return;   /* stale binding: no request */
    }
    mark_failed(d, d->svc->dial_step(d->svc, SVC_DIAL_KEY(d->page, d->knob), d->modes[mode], d->mcfg[mode], net));
    svc_io_unlock(d->svc);
}

static int cb_count(void *ctx, int mode)
{
    dial_t *d = ctx;
    return d->svc->dial_count(d->svc, SVC_DIAL_KEY(d->page, d->knob), d->modes[mode], d->mcfg[mode]);
}

static int cb_current(void *ctx, int mode)
{
    dial_t *d = ctx;
    return d->svc->dial_current(d->svc, SVC_DIAL_KEY(d->page, d->knob), d->modes[mode], d->mcfg[mode]);
}

static bool cb_apply(void *ctx, int mode, int idx)
{
    dial_t *d = ctx;
    if (svc_io_lock(d->svc, IO_WAIT_MS) != ESP_OK) {
        mark_failed(d, -1);
        return false;
    }
    if (!dial_current_ok(d)) {
        svc_io_unlock(d->svc);
        return true;   /* stale binding: no request, and nothing to try again */
    }
    d->failed = 0;
    int rc = d->svc->dial_apply(d->svc, SVC_DIAL_KEY(d->page, d->knob), d->modes[mode], d->mcfg[mode], idx);
    mark_failed(d, rc);
    svc_io_unlock(d->svc);
    return rc == 0 || rc == SVC_DIAL_GONE;
}

static bool cb_prepare(void *ctx, int mode, bool run)
{
    dial_t *d = ctx;
    if (!d->svc->dial_prepare) {
        return false;
    }
    int key = SVC_DIAL_KEY(d->page, d->knob);
    if (!run) {
        return d->svc->dial_prepare(d->svc, key, d->modes[mode], d->mcfg[mode], false) > 0;
    }
    d->failed = 0;
    if (svc_io_lock(d->svc, ENTER_WAIT_MS) != ESP_OK) {   /* every knob waits meanwhile: rather an error, and another tick tries again */
        mark_failed(d, -1);
        return false;
    }
    if (dial_current_ok(d)) {   /* stale binding: no request */
        int rc = d->svc->dial_prepare(d->svc, key, d->modes[mode], d->mcfg[mode], true);
        mark_failed(d, rc ? rc : d->svc->dial_prepare(d->svc, key, d->modes[mode], d->mcfg[mode], false));   /* still wanted: failed */
    }
    svc_io_unlock(d->svc);
    return true;
}

static void cb_changed(void *ctx)
{
    show(ctx);
}

static svc_dial_cb_t cb_for(dial_t *d)
{
    svc_dial_cb_t cb = { d, cb_enter, cb_step, cb_count, cb_current, cb_apply, cb_changed, cb_prepare };
    return cb;
}

/* ---------------------------------------------------------------- binding to the config */

static uint32_t cfg_sig(const cJSON *cfg)
{
    char *txt = cJSON_PrintUnformatted(cfg);
    uint32_t sig = txt ? fnv(txt) : 0;
    free(txt);
    return sig;
}

static void unbind(dial_t *d)
{
    if (d->bound) {
        svc_view_t v;   /* the service forgets the candidate this dial showed: another dial may be choosing from it */
        d->svc->dial_view(d->svc, SVC_DIAL_KEY(d->page, d->knob), d->modes[d->st.cur], d->mcfg[d->st.cur], -1, 0, &v);
        config_overlay_knob_reset(d->page, d->knob);
        side_clear(d->page, d->knob);
        config_request_redraw();
    }
    cJSON_Delete(d->cfg);
    memset(d, 0, sizeof(*d));
}

/* Make d match the knob's current "dial" config. Keeps the runtime state (current mode) when the config did not change.
 * Returns false when the knob has no (usable) dial. */
static bool bind(dial_t *d, int page, int knob)
{
    uint32_t gen = config_generation();   /* read BEFORE the config: a swap in between only makes the binding look older */
    cJSON *cfg = config_dup_knob_dial(page, knob);
    if (!cfg) {
        unbind(d);
        return false;
    }
    uint32_t sig = cfg_sig(cfg);
    if (d->bound && d->sig == sig) {
        cJSON_Delete(cfg);
        d->gen = gen;
        return true;
    }
    unbind(d);
    const cJSON *sv = cJSON_GetObjectItem(cfg, "service");
    const svc_service_t *s = cJSON_IsString(sv) ? svc_find(sv->valuestring) : NULL;
    const cJSON *modes = cJSON_GetObjectItem(cfg, "modes");
    int n = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, modes) {
        const cJSON *id = cJSON_GetObjectItem(it, "mode");
        const svc_mode_t *m = (s && cJSON_IsString(id)) ? svc_find_mode(s, id->valuestring) : NULL;
        if (!m || n >= SVC_DIAL_MAX_MODES) {
            n = 0;
            break;
        }
        d->modes[n] = m;
        d->mcfg[n] = it;
        n++;
    }
    if (!s || n == 0) {
        ESP_LOGW(TAG, "knob %d (page %d): dial config unusable", knob, page);
        cJSON_Delete(cfg);
        memset(d, 0, sizeof(*d));
        return false;
    }
    d->cfg = cfg;   /* mcfg[] points into it */
    d->svc = s;
    d->sig = sig;
    d->gen = gen;
    d->page = page;
    d->knob = knob;
    d->bound = true;
    svc_dial_init(&d->st, d->modes, n);
    svc_dial_cb_t cb = cb_for(d);
    svc_dial_start(&d->st, &cb, now_ms());
    return true;
}

/* A config replacement drops every binding whose dial was removed or changed on ANY page (a pending candidate of a stale
 * binding must never run); unchanged dials keep their runtime state (current mode). */
static void drop_stale_bindings(void)
{
    for (int p = 0; p < CONFIG_MAX_PAGES; p++) {
        for (int k = 1; k < KNOBS; k++) {
            dial_t *d = &s_dials[p][k];
            if (!d->bound) {
                continue;
            }
            cJSON *cfg = config_dup_knob_dial(p, k);
            bool same = cfg && cfg_sig(cfg) == d->sig;
            cJSON_Delete(cfg);
            if (!same) {
                unbind(d);
            }
        }
    }
}

static void rebind_active_page(void)
{
    int page = config_active_page();
    if (page < 0 || page >= CONFIG_MAX_PAGES) {
        return;
    }
    for (int k = 1; k < KNOBS; k++) {
        dial_t *d = &s_dials[page][k];
        if (config_knob_has_dial(page, k, NULL)) {
            if (bind(d, page, k)) {
                show(d);
            }
        } else if (d->bound) {
            unbind(d);
        }
    }
}

/* ---------------------------------------------------------------- task */

/* REQ-0049: run the knob's configured "press" action on the actions worker. false = the knob has none. */
static bool press_action(const dial_t *d)
{
    cJSON *a = config_dup_knob_action(d->page, d->knob, CONFIG_KNOB_PRESS);
    if (!a) {
        return false;
    }
    esp_err_t e = actions_submit(a);   /* takes ownership */
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "press action of knob %d dropped: %s", d->knob, esp_err_to_name(e));
    }
    return true;
}

/* Keep the other candidates of this service on the page in step with d (playlist and song knob, svc_dial_relation()). */
static void relate(dial_t *d, bool committed)
{
    for (int k = 1; k < KNOBS; k++) {
        dial_t *o = &s_dials[d->page][k];
        if (o == d || !o->bound || o->svc != d->svc || !o->st.cand_pending) {
            continue;
        }
        svc_dial_rel_t r = svc_dial_relation(d->modes[d->st.cur], o->modes[o->st.cur], committed);
        if (r == SVC_REL_TOUCH) {
            svc_dial_touch(&o->st, now_ms());
        } else if (r == SVC_REL_CANCEL) {
            svc_dial_cb_t cb = cb_for(o);
            svc_dial_cancel(&o->st, &cb, now_ms());
        }
    }
}

/* Keep a candidate whose long name is on its way across the side screen, and the ones it belongs to: without its playlist a song goes too. */
static void hold_read(void)
{
    const int page = config_active_page();
    for (int k = 1; page >= 0 && page < CONFIG_MAX_PAGES && k < KNOBS; k++) {
        xSemaphoreTake(s_side_mx, portMAX_DELAY);
        const uint64_t until = s_side[k].page == page && s_side[k].choosing ? s_side[k].run.until : 0;   /* kept: turning back to the same one counts */
        xSemaphoreGive(s_side_mx);
        dial_t *d = &s_dials[page][k];
        if (until <= now_ms() || !d->bound || !d->st.cand_pending) {
            continue;
        }
        svc_dial_hold(&d->st, until);
        for (int j = 1; j < KNOBS; j++) {
            dial_t *o = &s_dials[page][j];
            if (o != d && o->bound && o->svc == d->svc &&
                svc_dial_relation(d->modes[d->st.cur], o->modes[o->st.cur], false) == SVC_REL_TOUCH) {
                svc_dial_hold(&o->st, until);
            }
        }
    }
}

static void task(void *arg)
{
    (void)arg;
    for (;;) {
        uint64_t now = now_ms();
        int wait = -1;
        for (int p = 0; p < CONFIG_MAX_PAGES; p++) {
            for (int k = 1; k < KNOBS; k++) {
                dial_t *d = &s_dials[p][k];
                if (!d->bound) {
                    continue;
                }
                int w = svc_dial_wait_ms(&d->st, now);
                if (d->failed) {   /* come back to redraw the normal text once the error display is over */
                    int left = d->err_until > now ? (int)(d->err_until - now) : 0;
                    w = (w < 0 || left < w) ? left : w;
                }
                if (w >= 0 && (wait < 0 || w < wait)) {
                    wait = w;
                }
            }
        }
        ulTaskNotifyTake(pdTRUE, wait < 0 ? portMAX_DELAY : pdMS_TO_TICKS(wait) + 1);

        uint32_t cg = config_generation();
        if (cg != s_seen_gen) {   /* a config swap whose reload event was lost (queue full) is still noticed */
            s_seen_gen = cg;
            __atomic_store_n(&s_cfg_dirty, 1, __ATOMIC_RELEASE);
        }
        if (__atomic_exchange_n(&s_cfg_dirty, 0, __ATOMIC_ACQ_REL)) {
            drop_stale_bindings();
            rebind_active_page();
        }
        if (__atomic_exchange_n(&s_show_dirty, 0, __ATOMIC_ACQ_REL)) {
            int ap = config_active_page();
            for (int k = 1; ap >= 0 && ap < CONFIG_MAX_PAGES && k < KNOBS; k++) {
                if (s_dials[ap][k].bound) {
                    show(&s_dials[ap][k]);
                }
            }
        }
        svc_inq_evt_t ev;
        while (inq_pop(&ev)) {   /* input in arrival order, each on the page it happened on */
            if (ev.page < 0 || ev.page >= CONFIG_MAX_PAGES || ev.knob < 1 || ev.knob >= KNOBS) {
                continue;
            }
            dial_t *d = &s_dials[ev.page][ev.knob];
            if (!bind(d, ev.page, ev.knob)) {
                continue;
            }
            svc_dial_cb_t cb = cb_for(d);
            if (ev.press) {
                for (int n = 0; n < ev.n_press; n++) {
                    if (svc_dial_press_blind(&d->st, ev.at)) {
                        ESP_LOGW(TAG, "knob %d: %d press(es) made before the screen changed ignored", d->knob, ev.n_press - n);
                        break;
                    }
                    bool idle = svc_dial_press_idle(&d->st);
                    if (idle && svc_inq_action_late(&ev, now_ms())) {
                        ESP_LOGW(TAG, "knob %d: %d late press(es) ignored", d->knob, ev.n_press - n);
                        break;
                    }
                    if (svc_inq_press_stale(&ev, &d->st, config_generation())) {
                        ESP_LOGW(TAG, "knob %d: %d press(es) made before the config changed ignored", d->knob, ev.n_press - n);
                        break;
                    }
                    bool acted = idle && press_action(d);
                    svc_dial_press_t pr = svc_dial_press(&d->st, &cb, acted, now_ms());
                    if (pr == SVC_DIAL_COMMIT || pr == SVC_DIAL_COMMIT_FAILED) {
                        /* Impatient presses made while the request ran must not act on what comes after it (pause the music that
                         * just started, change the mode, send it again). */
                        svc_dial_touch(&d->st, now_ms());
                        if (pr == SVC_DIAL_COMMIT) {
                            relate(d, true);
                        } else if (d->modes[d->st.cur]->browse == SVC_BROWSE_CHILD) {
                            relate(d, false);   /* the list stays as long as its song can be tried again */
                        }
                        inq_drop_presses(d->page, d->knob);
                        break;
                    }
                }
            } else if (ev.delta) {
                d->err_until = 0;   /* show the new candidate, not the old error: a press chooses what is shown (REQ-0046). "failed" stays
                                       set, so the screen is redrawn below even when the rotation changes nothing */
                svc_dial_rotate(&d->st, &cb, ev.delta, now_ms());
                svc_dial_shown(&d->st, now_ms());   /* loading the list may have taken a while */
                if (d->st.cand_pending) {
                    relate(d, false);
                }
            }
        }
        hold_read();   /* always between the input and svc_dial_tick(): touching a dial ends what it was held for */
        now = now_ms();
        for (int p = 0; p < CONFIG_MAX_PAGES; p++) {
            for (int k = 1; k < KNOBS; k++) {
                dial_t *d = &s_dials[p][k];
                if (d->bound) {
                    svc_dial_cb_t cb = cb_for(d);
                    svc_dial_tick(&d->st, &cb, now_ms());   /* not `now`: another dial of this loop may have waited for a request */
                    if (d->failed && now >= d->err_until) {
                        show(d);   /* error display over */
                    }
                }
            }
        }
        bool any_stale = false;
        for (int p = 0; p < CONFIG_MAX_PAGES; p++) {
            for (int k = 1; k < KNOBS; k++) {
                if (s_dials[p][k].bound && s_dials[p][k].stale) {
                    unbind(&s_dials[p][k]);
                    any_stale = true;
                }
            }
        }
        if (any_stale) {
            drop_stale_bindings();
            rebind_active_page();
        }
    }
}

esp_err_t svc_task_start(void)
{
    if (s_task) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_side_mx) {
        s_side_mx = xSemaphoreCreateMutexStatic(&s_side_mx_buf);
        for (int k = 0; k < KNOBS; k++) {
            s_side[k].page = -1;
        }
    }
    if (xTaskCreate(task, "svc_dial", 12288, NULL, 4, &s_task) != pdPASS) {
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* ---------------------------------------------------------------- event-loop side (never blocks) */

static bool hit(int knob, int *page)
{
    return s_task && knob >= 1 && knob < KNOBS && config_knob_has_dial(-1, knob, page);
}

bool services_dial_rotate(int knob_id, int delta)
{
    int page;
    if (!hit(knob_id, &page)) {
        return false;
    }
    bool kept = inq_push(page, knob_id, false, delta);
    xTaskNotifyGive(s_task);
    if (!kept) {
        ESP_LOGW(TAG, "input queue full: rotation of knob %d dropped", knob_id);
    }
    return true;   /* the dial owns the knob either way: a dropped input must never fall back to the legacy cw/ccw action */
}

bool services_dial_press(int knob_id)
{
    int page;
    if (!hit(knob_id, &page)) {
        return false;
    }
    bool kept = inq_push(page, knob_id, true, 0);
    xTaskNotifyGive(s_task);
    if (!kept) {
        ESP_LOGW(TAG, "input queue full: press of knob %d dropped", knob_id);
    }
    return true;   /* see services_dial_rotate() */
}

void services_dial_redraw(void)
{
    if (s_task) {
        __atomic_store_n(&s_show_dirty, 1, __ATOMIC_RELEASE);
        xTaskNotifyGive(s_task);
    }
}

void services_dial_config_changed(void)
{
    if (s_task) {
        __atomic_store_n(&s_cfg_dirty, 1, __ATOMIC_RELEASE);
        xTaskNotifyGive(s_task);
    }
}
