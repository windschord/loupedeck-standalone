/* ESP32 implementation of script_host_t: bridges the Berry modules to config overlays, loupedeck, actions. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "actions.h"
#include "config.h"
#include "loupedeck.h"
#include "script.h"
#include "script_priv.h"
#include "crashlog.h"
#include "script_vm.h"
#include "services.h"
#include "spotify.h"

/* Leaves the native section of a slow call (net.http, spotify): the time spent inside does not count against the script's
 * budget. The deadline is extended BEFORE leaving, so the supervisor never sees the short post-native limit with the old
 * deadline (this is the only place that adds the time; the Berry wrappers do not). */
static void native_leave_extend(int64_t t0_us)
{
    /* same clock as the VM (whole milliseconds): the difference of the truncated values, not the truncated difference */
    int64_t ms = esp_timer_get_time() / 1000 - t0_us / 1000;
    script_vm_extend_deadline(ms > 0 ? (uint32_t)ms : 0);
    script_native_leave();
}

/* Marks a native call as in progress: the supervisor allows blocking natives (net.http) a longer grace period. */
#define NATIVE(name, expr) ({ script_native_enter(name); __typeof__(expr) _r = (expr); script_native_leave(); _r; })

static int h_label(int page, int key, const char *text)
{
    esp_err_t e = NATIVE("ld.label", config_overlay_key_label(page, key, text));
    if (e == ESP_OK) {
        script_mark_dirty();
    }
    return e == ESP_OK ? 0 : -1;
}

static int h_bg(int page, int key, uint8_t r, uint8_t g, uint8_t b)
{
    esp_err_t e = NATIVE("ld.bg", config_overlay_key_bg(page, key, r, g, b));
    if (e == ESP_OK) {
        script_mark_dirty();
    }
    return e == ESP_OK ? 0 : -1;
}

static int h_key_state(int page, int key, int state, const char *text)
{
    config_key_state_t st = state < 0 ? CONFIG_STATE_UNKNOWN : state ? CONFIG_STATE_ON : CONFIG_STATE_OFF;
    esp_err_t e = NATIVE("ld.key_state", config_overlay_key_state(page, key, st, text));
    if (e == ESP_OK) {
        script_mark_dirty();
    }
    return e == ESP_OK ? 0 : -1;
}

static int h_knob_label(int page, int knob, const script_knob_label_t *ov)
{
    config_knob_label_ov_t o = { .label = ov->text, .icon = ov->icon, .has_fg = ov->has_fg, .has_bg = ov->has_bg };
    memcpy(o.fg, ov->fg, 3);
    memcpy(o.bg, ov->bg, 3);
    esp_err_t e = NATIVE("ld.knob_label", config_overlay_knob_label(page, knob, &o));
    if (e == ESP_OK) {
        script_mark_dirty();
    }
    return e == ESP_OK ? 0 : -1;
}

static int h_knob_value(int page, int knob, double value, double vmin, double vmax)
{
    esp_err_t e = NATIVE("ld.knob_value", config_overlay_knob_value(page, knob, value, vmin, vmax));
    if (e == ESP_OK) {
        script_mark_dirty();
    }
    return e == ESP_OK ? 0 : -1;
}

static int h_redraw(int key)
{
    (void)key; /* redraw_all() only touches keys whose render signature changed, so one request covers any key */
    script_clear_dirty();
    if (config_request_redraw() != ESP_OK) {
        script_mark_dirty();   /* event queue full: the script task retries shortly (script_task.c flush_dirty) */
    }
    return 0;
}

static int h_button_color(int id, uint8_t r, uint8_t g, uint8_t b)
{
    esp_err_t e = NATIVE("ld.button_color", config_overlay_button_color(id, r, g, b));
    if (e == ESP_OK) {
        script_mark_dirty();
    }
    return e == ESP_OK ? 0 : -1;
}

static int h_vibrate(int pattern)
{
    return NATIVE("ld.vibrate", ld_vibrate((uint8_t)pattern)) == ESP_OK ? 0 : -1;
}

static int h_page_index(int idx) { return NATIVE("ld.page", config_set_active_page(idx)) == ESP_OK ? 0 : -1; }
static int h_page_name(const char *n) { return NATIVE("ld.page", config_set_active_page_by_name(n)) == ESP_OK ? 0 : -1; }

static int h_brightness(int level)
{
    esp_err_t e = NATIVE("ld.brightness", config_overlay_brightness(level));
    if (e == ESP_OK) {
        script_mark_dirty();
    }
    return e == ESP_OK ? 0 : -1;
}

static void h_log(const char *line) { script_native_enter("print"); script_log_line(line); script_native_leave(); }

static esp_http_client_method_t method_of(const char *m)
{
    if (!strcasecmp(m, "GET")) return HTTP_METHOD_GET;
    if (!strcasecmp(m, "POST")) return HTTP_METHOD_POST;
    if (!strcasecmp(m, "PUT")) return HTTP_METHOD_PUT;
    if (!strcasecmp(m, "PATCH")) return HTTP_METHOD_PATCH;
    if (!strcasecmp(m, "DELETE")) return HTTP_METHOD_DELETE;
    if (!strcasecmp(m, "HEAD")) return HTTP_METHOD_HEAD;
    return HTTP_METHOD_MAX;
}

/* ---- net.http ------------------------------------------------------------------------------------------------
 * esp_http_client_read()/fetch_headers() loop over recv() internally, each recv() with the full socket timeout, so a
 * server that drips one byte per timeout keeps ONE call running far beyond any deadline, and the library offers no
 * way to abort it from another task (esp_http_client_cancel_request() closes and reconnects; there is no public
 * socket accessor). The request therefore runs on a short-lived helper task and the script task waits for it with a
 * hard deadline: at the deadline the job is marked abandoned and the script task returns "timeout" immediately; the
 * helper finishes by itself (it checks the flag between phases and between small reads, and frees everything it owns,
 * including the connection). The job is reference counted and owns copies of all request data, because the Berry
 * strings behind the request may be collected once the script task has moved on. Covers DNS, connect, TLS, send,
 * headers and body. Host tests cannot run this (needs esp_http_client); it is covered by the firmware build only. */

#define HTTP_TASK_STACK  12288
#define SCRIPT_HTTP_MAX_INFLIGHT 2   /* net.http helpers alive at once (one running + at most one still draining a timed-out request) */
#define HTTP_READ_CHUNK  64      /* bytes per esp_http_client_read(): bounds how long one library call can drip */

static int s_http_inflight;

enum { JOB_RUNNING = 0, JOB_DONE = 1, JOB_ABANDONED = 2 };

typedef struct {
    int refs;
    int state;
    SemaphoreHandle_t done;
    esp_http_client_method_t method;
    char *url, *body;
    int n_headers;
    char *hn[SCRIPT_HTTP_MAX_HEADERS], *hv[SCRIPT_HTTP_MAX_HEADERS];
    int timeout_ms;
    int64_t deadline_us;
    int status;
    char *rbody;
    size_t rlen;
    char error[64];
} http_job_t;

static void job_release(http_job_t *j)
{
    if (__atomic_sub_fetch(&j->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        free(j->url);
        free(j->body);
        for (int i = 0; i < j->n_headers; i++) {
            free(j->hn[i]);
            free(j->hv[i]);
        }
        free(j->rbody);
        if (j->done) {
            vSemaphoreDelete(j->done);
        }
        free(j);
    }
}

static bool job_abandoned(http_job_t *j) { return __atomic_load_n(&j->state, __ATOMIC_ACQUIRE) == JOB_ABANDONED; }

/* Milliseconds left of the whole request, or 0 when the deadline has passed or the caller gave up. */
static int job_left_ms(http_job_t *j)
{
    if (job_abandoned(j)) {
        return 0;
    }
    int64_t left = (j->deadline_us - esp_timer_get_time()) / 1000;
    return left <= 0 ? 0 : (left > 0x7fffffff ? 0x7fffffff : (int)left);
}

/* Runs the request. Sets j->status/rbody/rlen on success, j->error on any transport failure. A complete non-2xx
 * answer is a normal result; a body longer than SCRIPT_HTTP_MAX_BODY is truncated by design (not an error). */
static void http_run(http_job_t *j)
{
    const char *fail = NULL;
    char *buf = NULL;
    esp_http_client_config_t cfg = { .url = j->url, .method = j->method, .timeout_ms = j->timeout_ms, .buffer_size = 1024 };
    if (!strncmp(j->url, "https://", 8)) {
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
    }
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        strlcpy(j->error, "out of memory", sizeof(j->error));
        return;
    }
    for (int i = 0; i < j->n_headers; i++) {
        esp_err_t he = esp_http_client_set_header(c, j->hn[i], j->hv[i]);
        if (he != ESP_OK) {   /* (allocation of the header entry failed) never send the request without the header */
            snprintf(j->error, sizeof(j->error), "header '%.24s': %s", j->hn[i], esp_err_to_name(he));
            esp_http_client_cleanup(c);
            return;
        }
    }
    int blen = j->body ? (int)strlen(j->body) : 0;
    int left = job_left_ms(j);
    if (!left) {
        fail = "timeout";
    } else {
        esp_http_client_set_timeout_ms(c, left);
        esp_err_t e = esp_http_client_open(c, blen);
        if (e == ESP_OK && blen && esp_http_client_write(c, j->body, blen) != blen) {
            e = ESP_FAIL;
        }
        if (e != ESP_OK) {
            fail = esp_err_to_name(e);
        }
    }
    if (!fail) {
        left = job_left_ms(j);
        if (!left) {
            fail = "timeout";
        } else {
            esp_http_client_set_timeout_ms(c, left);
            if (esp_http_client_fetch_headers(c) < 0) {
                fail = "no response headers";
            }
        }
    }
    int status = fail ? 0 : esp_http_client_get_status_code(c);
    size_t n = 0;
    if (!fail) {
        buf = malloc(SCRIPT_HTTP_MAX_BODY + 1);
        if (!buf) {
            fail = "out of memory";
        }
    }
    bool body_expected = !fail && j->method != HTTP_METHOD_HEAD && status != 204 && status != 304 && status >= 200;
    while (!fail && body_expected && n < SCRIPT_HTTP_MAX_BODY) {
        left = job_left_ms(j);
        if (!left) {
            fail = "timeout";
            break;
        }
        esp_http_client_set_timeout_ms(c, left);
        size_t want = SCRIPT_HTTP_MAX_BODY - n;
        int r = esp_http_client_read(c, buf + n, (int)(want < HTTP_READ_CHUNK ? want : HTTP_READ_CHUNK));
        if (r < 0) {
            fail = r == -ESP_ERR_HTTP_EAGAIN ? "timeout" : "read error";
        } else if (r == 0) {
            if (!esp_http_client_is_complete_data_received(c)) {
                fail = "connection closed before the whole body arrived";
            }
            break;
        } else {
            n += (size_t)r;
        }
    }
    if (fail) {
        strlcpy(j->error, fail, sizeof(j->error));
        free(buf);
    } else {
        buf[n] = 0;
        j->status = status;
        j->rbody = buf;
        j->rlen = n;
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
}

static void http_task(void *arg)
{
    http_job_t *j = arg;
    http_run(j);
    int expect = JOB_RUNNING;
    if (__atomic_compare_exchange_n(&j->state, &expect, JOB_DONE, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        xSemaphoreGive(j->done);
    }   /* else: the script task gave up; nobody wants the result */
    job_release(j);
    __atomic_sub_fetch(&s_http_inflight, 1, __ATOMIC_ACQ_REL);
    vTaskDelete(NULL);
}

static char *dup_or_null(const char *s) { return s ? strdup(s) : NULL; }

/* Blocking on the script task, bounded by rq->timeout_ms for the whole request. Any transport failure (connect, send,
 * headers, body read, truncated body, out of memory, deadline) returns -1 with status 0 and an error text. */
static int h_http(const script_http_req_t *rq, script_http_res_t *rs)
{
    int64_t t0_us = esp_timer_get_time();
    script_native_enter("net.http");
    int ret = -1;
    esp_http_client_method_t m = method_of(rq->method);
    if (m == HTTP_METHOD_MAX || (strncmp(rq->url, "http://", 7) && strncmp(rq->url, "https://", 8))) {
        strlcpy(rs->error, "bad method or url", sizeof(rs->error));
        goto out;
    }
    /* A helper that is stuck in a blocking recv() is not interrupted (IDF 6 has esp_http_client_get_socket(), not used yet), it ends at
     * the latest when that recv times out. Cap how many such helpers (each a task + socket) can pile up. */
    if (__atomic_add_fetch(&s_http_inflight, 1, __ATOMIC_ACQ_REL) > SCRIPT_HTTP_MAX_INFLIGHT) {
        __atomic_sub_fetch(&s_http_inflight, 1, __ATOMIC_ACQ_REL);
        strlcpy(rs->error, "busy", sizeof(rs->error));
        goto out;
    }
    http_job_t *j = calloc(1, sizeof(*j));
    if (!j) {
        __atomic_sub_fetch(&s_http_inflight, 1, __ATOMIC_ACQ_REL);
        strlcpy(rs->error, "out of memory", sizeof(rs->error));
        goto out;
    }
    j->refs = 2;   /* script task + helper */
    j->method = m;
    j->timeout_ms = rq->timeout_ms;
    j->deadline_us = esp_timer_get_time() + (int64_t)rq->timeout_ms * 1000;
    j->url = strdup(rq->url);
    j->body = dup_or_null(rq->body);
    bool ok = j->url && (!rq->body || j->body);
    for (int i = 0; ok && i < rq->n_headers; i++) {
        j->hn[i] = strdup(rq->hdr[i][0]);
        j->hv[i] = strdup(rq->hdr[i][1]);
        j->n_headers = i + 1;
        ok = j->hn[i] && j->hv[i];
    }
    j->done = xSemaphoreCreateBinary();
    if (!ok || !j->done || xTaskCreate(http_task, "script_http", HTTP_TASK_STACK, j, 4, NULL) != pdPASS) {
        strlcpy(rs->error, "out of memory", sizeof(rs->error));
        __atomic_sub_fetch(&s_http_inflight, 1, __ATOMIC_ACQ_REL);
        j->refs = 1;
        job_release(j);
        goto out;
    }
    /* the helper's own deadline is the same; the grace only covers scheduling */
    xSemaphoreTake(j->done, pdMS_TO_TICKS(rq->timeout_ms));
    /* Anything that completes after the deadline is a timeout, even if the helper happened to finish in the meantime */
    if (esp_timer_get_time() > j->deadline_us) {
        __atomic_store_n(&j->state, JOB_ABANDONED, __ATOMIC_RELEASE);   /* (a no-op if it already finished) */
        strlcpy(rs->error, "timeout", sizeof(rs->error));
        job_release(j);
        goto out;
    }
    int expect = JOB_RUNNING;
    if (__atomic_compare_exchange_n(&j->state, &expect, JOB_ABANDONED, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        strlcpy(rs->error, "timeout", sizeof(rs->error));   /* woke early without a result: give up */
        job_release(j);
        goto out;
    }
    if (j->error[0]) {
        strlcpy(rs->error, j->error, sizeof(rs->error));
    } else {
        rs->status = j->status;
        rs->body = j->rbody;   /* ownership moves to the caller (free()) */
        rs->len = j->rlen;
        j->rbody = NULL;
        ret = 0;
    }
    job_release(j);
out:
    native_leave_extend(t0_us);
    return ret;
}

static int h_mqtt(const char *topic, const char *payload, int qos, bool retain)
{
    return NATIVE("net.mqtt", actions_mqtt_publish(topic, payload, qos, retain)) == ESP_OK ? 0 : -1;
}

static int h_wol(const char *mac, const char *bc)
{
    return NATIVE("net.wol", actions_wol_send(mac, bc)) == ESP_OK ? 0 : -1;
}

static int h_read_script(const char *name, char **buf, size_t *len)
{
    char fn[40];
    snprintf(fn, sizeof(fn), "%s.be", name);
    return NATIVE("ld.include", script_store_read(fn, buf, len)) == ESP_OK ? 0 : -1;
}

/* ---- Spotify ----------------------------------------------------------------------------------------------
 * A Spotify call does TLS (handshake needs several KB of stack, the script task has a small margin) and may wait for the
 * service's io lock (up to 10 s) plus several socket operations (5 s each), which can exceed the supervisor's native grace
 * period. So it runs on a helper task (same pattern as net.http: reference counted job that owns all its data) and the
 * script task waits with a hard overall deadline; on timeout the job is abandoned (the helper finishes by itself and
 * frees everything) and the call returns an error. The services never wait for the script task, so no deadlock. */
#define SP_TASK_STACK   14336
#define SP_DEADLINE_MS  15000
#define SP_MAX_INFLIGHT 2

static int s_sp_inflight;

typedef struct {
    int refs, state;
    SemaphoreHandle_t done;
    bool now_playing;
    char op[24];
    cJSON *params;          /* owned */
    spotify_np_t np;
    esp_err_t e;
    char err[160];
    int64_t deadline_us;    /* absolute: the script call is over at this time */
    int64_t finish_us;      /* when the helper finished (written before state becomes DONE) */
} sp_job_t;

static void sp_job_release(sp_job_t *j)
{
    if (__atomic_sub_fetch(&j->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        cJSON_Delete(j->params);
        if (j->done) {
            vSemaphoreDelete(j->done);
        }
        free(j);
    }
}

static void sp_task(void *arg)
{
    sp_job_t *j = arg;
    if (j->now_playing) {
        j->e = spotify_now_playing(&j->np, j->err, sizeof(j->err));
    } else {
        j->e = services_call_until("spotify", j->op, j->params, j->deadline_us, j->err, sizeof(j->err));
    }
    j->finish_us = esp_timer_get_time();
    int expect = JOB_RUNNING;
    if (__atomic_compare_exchange_n(&j->state, &expect, JOB_DONE, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        xSemaphoreGive(j->done);
    }   /* else: the script task gave up */
    sp_job_release(j);
    __atomic_sub_fetch(&s_sp_inflight, 1, __ATOMIC_ACQ_REL);
    vTaskDelete(NULL);
}

/* Runs the job (takes ownership of params) and waits at most SP_DEADLINE_MS. Returns the job (caller must sp_job_release)
 * with state DONE, or NULL after writing the reason to err. */
static sp_job_t *sp_run(bool now_playing, const char *op, cJSON *params, char *err, size_t err_len)
{
    int64_t t0_us = esp_timer_get_time();
    script_native_enter(now_playing ? "spotify.now_playing" : "spotify.cmd");
    sp_job_t *j = NULL;
    if (__atomic_add_fetch(&s_sp_inflight, 1, __ATOMIC_ACQ_REL) > SP_MAX_INFLIGHT) {
        __atomic_sub_fetch(&s_sp_inflight, 1, __ATOMIC_ACQ_REL);
        strlcpy(err, "Spotify を処理中です (しばらくして再試行してください)", err_len);
        cJSON_Delete(params);
        goto out;
    }
    j = calloc(1, sizeof(*j));
    if (!j) {
        __atomic_sub_fetch(&s_sp_inflight, 1, __ATOMIC_ACQ_REL);
        strlcpy(err, "out of memory", err_len);
        cJSON_Delete(params);
        goto out;
    }
    j->refs = 2;   /* script task + helper */
    j->deadline_us = t0_us + (int64_t)SP_DEADLINE_MS * 1000;
    j->now_playing = now_playing;
    j->params = params;
    if (op) {
        strlcpy(j->op, op, sizeof(j->op));
    }
    j->done = xSemaphoreCreateBinary();
    if (!j->done || xTaskCreate(sp_task, "script_spotify", SP_TASK_STACK, j, 4, NULL) != pdPASS) {
        strlcpy(err, "out of memory", err_len);
        __atomic_sub_fetch(&s_sp_inflight, 1, __ATOMIC_ACQ_REL);
        j->refs = 1;
        sp_job_release(j);
        j = NULL;
        goto out;
    }
    xSemaphoreTake(j->done, pdMS_TO_TICKS(SP_DEADLINE_MS));
    int expect = JOB_RUNNING;
    bool late = __atomic_compare_exchange_n(&j->state, &expect, JOB_ABANDONED, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    /* a result that was published after the deadline is a timeout too (the helper does not judge the time itself) */
    if (late || j->finish_us > j->deadline_us) {
        strlcpy(err, "Spotify から時間内に応答がありませんでした (タイムアウト。操作の結果は不明です)", err_len);
        sp_job_release(j);
        j = NULL;
    }
out:
    native_leave_extend(t0_us);
    return j;
}

static int h_spotify_now_playing(script_spotify_np_t *out, char *err, size_t err_len)
{
    sp_job_t *j = sp_run(true, NULL, NULL, err, err_len);
    if (!j) {
        return -1;
    }
    int ret = -1;
    if (j->e == ESP_OK) {
        out->active = j->np.active;
        out->playing = j->np.is_playing;
        out->shuffle = j->np.shuffle;
        out->volume = j->np.volume;
        svc_utf8_copy(out->repeat, sizeof(out->repeat), j->np.repeat);
        svc_utf8_copy(out->title, sizeof(out->title), j->np.title);
        svc_utf8_copy(out->artist, sizeof(out->artist), j->np.artist);
        svc_utf8_copy(out->device, sizeof(out->device), j->np.device);
        ret = 0;
    } else {
        svc_utf8_copy(err, err_len, j->err[0] ? j->err : esp_err_to_name(j->e));
    }
    sp_job_release(j);
    return ret;
}

static int h_spotify_cmd(const char *op, const char *str, int value, bool has_value, char *err, size_t err_len)
{
    /* the one optional argument becomes the operation's parameter (see the op table in spotify_core.c) */
    cJSON *p = cJSON_CreateObject();
    if (!p) {
        strlcpy(err, "out of memory", err_len);
        return -1;
    }
    bool added = true;
    if (has_value) {
        added = cJSON_AddNumberToObject(p, (!strcmp(op, "volume_set")) ? "value" : "step", value) != NULL;
    } else if (str) {
        const char *key = !strcmp(op, "transfer_device") ? "device" : "uri";
        added = cJSON_AddStringToObject(p, key, str) != NULL;
    }
    if (!added) {   /* never send the command without the argument the script gave (it would run with a default) */
        cJSON_Delete(p);
        strlcpy(err, "out of memory", err_len);
        return -1;
    }
    sp_job_t *j = sp_run(false, op, p, err, err_len);   /* takes p */
    if (!j) {
        return -1;
    }
    int ret = j->e == ESP_OK ? 0 : -1;
    if (ret != 0) {
        svc_utf8_copy(err, err_len, j->err[0] ? j->err : esp_err_to_name(j->e));
    }
    sp_job_release(j);
    return ret;
}

static void h_set_tick(int ms) { script_set_tick_ms(ms); }
static uint32_t h_now(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static int h_save(const char *name, const char *json) { return NATIVE("ld.save", (int)script_data_store(name, json)); }
static int h_load(const char *name, char **json) { return NATIVE("ld.load", (int)script_data_fetch(name, json)); }

/* REQ-0030: a crash outside of native calls */
static void h_at(const char *src, int line) { crashlog_native(NULL, line ? src : NULL, line); }

const script_host_t SCRIPT_ESP_HOST = {
    .label = h_label, .bg = h_bg, .redraw = h_redraw, .button_color = h_button_color, .vibrate = h_vibrate,
    .page_index = h_page_index, .page_name = h_page_name, .brightness = h_brightness, .log = h_log,
    .http = h_http, .mqtt = h_mqtt, .wol = h_wol, .read_script = h_read_script, .set_tick = h_set_tick, .now_ms = h_now, .at = h_at,
    .save = h_save, .load = h_load,
    .spotify_now_playing = h_spotify_now_playing, .spotify_cmd = h_spotify_cmd,
    .knob_label = h_knob_label, .knob_value = h_knob_value, .key_state = h_key_state,
};
