/*
 * Dial runtime: one task owns every "dial" (knob config {"type":"service_dial",...}). The USB / event-loop task only adds
 * rotation ticks and press counts to atomic counters and wakes this task (never blocks, never loses a tick); this task runs the
 * state machine of svc_core.c (press cycles modes, rotation coalesced / debounced), calls the service hooks (blocking HTTPS)
 * and draws the result on the knob's side screen through the config overlay.
 * State is per (page, knob) and runtime only: nothing is written to flash.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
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
    const svc_service_t *svc;
    cJSON *cfg;
    const svc_mode_t *modes[SVC_DIAL_MAX_MODES];
    const cJSON *mcfg[SVC_DIAL_MAX_MODES];
    svc_dial_t st;
    int page, knob;
    bool failed;                   /* last hook failed: show "ERR" until err_until */
    uint32_t err_until;
} dial_t;

static dial_t s_dials[CONFIG_MAX_PAGES][KNOBS];
static int s_rot[KNOBS], s_press[KNOBS], s_hit_page[KNOBS];
static uint32_t s_cfg_dirty;
static TaskHandle_t s_task;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* ---------------------------------------------------------------- side screen */

static void show(dial_t *d)
{
    svc_view_t v;
    memset(&v, 0, sizeof(v));
    const svc_mode_t *m = d->modes[d->st.cur];
    bool err = d->failed && (int32_t)(now_ms() - d->err_until) < 0;
    if (err) {
        strlcpy(v.text, "ERR", sizeof(v.text));
    } else {
        d->failed = false;
        d->svc->dial_view(d->svc, d->knob, m, d->mcfg[d->st.cur], d->st.cand_pending ? d->st.cand : -1,
                          d->st.acc + d->st.inflight, &v);
    }
    /* Head line = the mode's symbol (never tofu); the Japanese label is only for the Web UI. Error: warning symbol. */
    const char *head = err ? SVC_SYM_WARNING : (m->icon && m->icon[0] ? m->icon : m->label);
    char label[64];
    svc_dial_label(label, sizeof(label), head, v.text);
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
        d->failed = true;
        d->err_until = now_ms() + ERR_SHOW_MS;
    }
}

static void cb_enter(void *ctx, int mode)
{
    dial_t *d = ctx;
    d->failed = false;
    if (svc_io_lock(d->svc, ENTER_WAIT_MS) != ESP_OK) {
        return;
    }
    mark_failed(d, d->svc->dial_enter(d->svc, d->knob, d->modes[mode], d->mcfg[mode]));
    svc_io_unlock(d->svc);
}

static void cb_step(void *ctx, int mode, int net)
{
    dial_t *d = ctx;
    if (svc_io_lock(d->svc, IO_WAIT_MS) != ESP_OK) {
        mark_failed(d, -1);
        return;
    }
    mark_failed(d, d->svc->dial_step(d->svc, d->knob, d->modes[mode], d->mcfg[mode], net));
    svc_io_unlock(d->svc);
}

static int cb_count(void *ctx, int mode)
{
    dial_t *d = ctx;
    return d->svc->dial_count(d->svc, d->knob, d->modes[mode], d->mcfg[mode]);
}

static int cb_current(void *ctx, int mode)
{
    dial_t *d = ctx;
    return d->svc->dial_current(d->svc, d->knob, d->modes[mode], d->mcfg[mode]);
}

static void cb_apply(void *ctx, int mode, int idx)
{
    dial_t *d = ctx;
    if (svc_io_lock(d->svc, IO_WAIT_MS) != ESP_OK) {
        mark_failed(d, -1);
        return;
    }
    mark_failed(d, d->svc->dial_apply(d->svc, d->knob, d->modes[mode], d->mcfg[mode], idx));
    svc_io_unlock(d->svc);
}

static void cb_changed(void *ctx)
{
    show(ctx);
}

static svc_dial_cb_t cb_for(dial_t *d)
{
    svc_dial_cb_t cb = { d, cb_enter, cb_step, cb_count, cb_current, cb_apply, cb_changed };
    return cb;
}

/* ---------------------------------------------------------------- binding to the config */

static uint32_t fnv(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) {
        h = (h ^ (uint8_t)*s) * 16777619u;
    }
    return h;
}

static void unbind(dial_t *d)
{
    if (d->bound) {
        config_overlay_knob_reset(d->page, d->knob);
        config_request_redraw();
    }
    cJSON_Delete(d->cfg);
    memset(d, 0, sizeof(*d));
}

/* Make d match the knob's current "dial" config. Keeps the runtime state (current mode) when the config did not change.
 * Returns false when the knob has no (usable) dial. */
static bool bind(dial_t *d, int page, int knob)
{
    cJSON *cfg = config_dup_knob_dial(page, knob);
    if (!cfg) {
        unbind(d);
        return false;
    }
    char *txt = cJSON_PrintUnformatted(cfg);
    uint32_t sig = txt ? fnv(txt) : 0;
    free(txt);
    if (d->bound && d->sig == sig) {
        cJSON_Delete(cfg);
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
    d->page = page;
    d->knob = knob;
    d->bound = true;
    svc_dial_init(&d->st, d->modes, n);
    svc_dial_cb_t cb = cb_for(d);
    svc_dial_start(&d->st, &cb, now_ms());
    return true;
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

static void task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t now = now_ms();
        int wait = -1;
        for (int p = 0; p < CONFIG_MAX_PAGES; p++) {
            for (int k = 1; k < KNOBS; k++) {
                dial_t *d = &s_dials[p][k];
                if (!d->bound) {
                    continue;
                }
                int w = svc_dial_wait_ms(&d->st, now);
                if (d->failed) {   /* come back to redraw the normal text once the error display is over */
                    int32_t left = (int32_t)(d->err_until - now);
                    left = left < 0 ? 0 : left;
                    w = (w < 0 || left < w) ? left : w;
                }
                if (w >= 0 && (wait < 0 || w < wait)) {
                    wait = w;
                }
            }
        }
        ulTaskNotifyTake(pdTRUE, wait < 0 ? portMAX_DELAY : pdMS_TO_TICKS(wait) + 1);

        if (__atomic_exchange_n(&s_cfg_dirty, 0, __ATOMIC_ACQ_REL)) {
            rebind_active_page();
        }
        for (int k = 1; k < KNOBS; k++) {
            int rot = __atomic_exchange_n(&s_rot[k], 0, __ATOMIC_ACQ_REL);
            int pr = __atomic_exchange_n(&s_press[k], 0, __ATOMIC_ACQ_REL);
            int page = __atomic_load_n(&s_hit_page[k], __ATOMIC_ACQUIRE);
            if ((!rot && !pr) || page < 0 || page >= CONFIG_MAX_PAGES) {
                continue;
            }
            dial_t *d = &s_dials[page][k];
            if (!bind(d, page, k)) {
                continue;
            }
            svc_dial_cb_t cb = cb_for(d);
            if (rot) {
                svc_dial_rotate(&d->st, &cb, rot, now_ms());
            }
            for (int i = 0; i < pr && i < SVC_DIAL_MAX_MODES; i++) {
                svc_dial_press(&d->st, &cb, now_ms());
            }
        }
        now = now_ms();
        for (int p = 0; p < CONFIG_MAX_PAGES; p++) {
            for (int k = 1; k < KNOBS; k++) {
                dial_t *d = &s_dials[p][k];
                if (d->bound) {
                    svc_dial_cb_t cb = cb_for(d);
                    svc_dial_tick(&d->st, &cb, now);
                    if (d->failed && (int32_t)(now - d->err_until) >= 0) {
                        show(d);   /* error display over */
                    }
                }
            }
        }
    }
}

esp_err_t svc_task_start(void)
{
    if (s_task) {
        return ESP_ERR_INVALID_STATE;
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
    __atomic_store_n(&s_hit_page[knob_id], page, __ATOMIC_RELEASE);
    __atomic_fetch_add(&s_rot[knob_id], delta, __ATOMIC_ACQ_REL);
    xTaskNotifyGive(s_task);
    return true;
}

bool services_dial_press(int knob_id)
{
    int page;
    if (!hit(knob_id, &page)) {
        return false;
    }
    __atomic_store_n(&s_hit_page[knob_id], page, __ATOMIC_RELEASE);
    __atomic_fetch_add(&s_press[knob_id], 1, __ATOMIC_ACQ_REL);
    xTaskNotifyGive(s_task);
    return true;
}

void services_dial_config_changed(void)
{
    if (s_task) {
        __atomic_store_n(&s_cfg_dirty, 1, __ATOMIC_RELEASE);
        xTaskNotifyGive(s_task);
    }
}
