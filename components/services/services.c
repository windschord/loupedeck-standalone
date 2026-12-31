/*
 * Service registry runtime: registration, NVS state, OAuth2 PKCE linking, HTTPS with token handling and the "service" /
 * "service_dial" action types. Pure logic lives in svc_core.c (host tested). Never log tokens, codes or verifiers.
 *
 * Locks per service:  io  serialises every network operation (token refresh + API calls); held for at most HTTP_TOTAL_MS (15 s)
 *                         per svc_api_call (see "svc_http: a hard total deadline"); an operation making k such calls holds it <= k x 15 s.
 *                     fin guards the state of the current "finish linking" attempt (waiter vs worker); order: fin, then st.
 *                     st  guards the small shared state (client_id, tokens, pending authorization, last error, generation);
 *                         held only briefly (no network I/O, but NVS writes of a few ms), so the httpd task can read the status any time.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_keep.h"
#include "psa/crypto.h"
#include "actions.h"
#include "services_internal.h"

static const char *TAG = "services";

#define HTTP_TIMEOUT_MS   5000    /* per socket operation (connect, TLS, send, recv) */
#define HTTP_TOTAL_MS     15000   /* whole svc_api_call / svc_http: hard bound of the io lock hold (helper task + abandon, see svc_http) */
#define BODY_MAX          (48 * 1024)
#define IO_WAIT_ACTION_MS 20000   /* a queued action waits for the previous operation (one svc_api_call holds the io lock <= HTTP_TOTAL_MS) */
#define PENDING_MAX_US    (30 * 60 * 1000000LL)
#define ACCESS_MARGIN_US  (60 * 1000000LL)
#define REFRESH_MAX       512
#define ACCESS_MAX        512
#define VERIFIER_MAX      132
#define ERR_MAX           256     /* Japanese text: 3 bytes per character */
#define NVS_KEY_CLIENT    "client_id"
#define NVS_KEY_REFRESH   "refresh"

typedef struct {
    const svc_service_t *svc;
    SemaphoreHandle_t io, st;         /* static mutexes (below): registering a service cannot fail for lack of memory */
    StaticSemaphore_t io_buf, st_buf;
    char ns[16];                      /* NVS namespace "svc_<id>" (<= 15 chars: ids are <= 11 chars) */
    char client_id[SVC_CLIENT_ID_MAX + 1];
    char refresh[REFRESH_MAX];
    char access[ACCESS_MAX];
    int64_t access_exp_us;
    uint32_t gen;                     /* bumped when the link is dropped: late token results are discarded */
    uint32_t attempt;                 /* bumped by every "authorize": a late code exchange of an older attempt is discarded */
    bool refresh_dirty;               /* the current refresh token (rotated) could not be written to NVS yet: retried later */
    bool unlink_pending;              /* the link was dropped in RAM but the NVS delete failed: reported as still linked */
    char last_err[ERR_MAX];           /* shared "last error" for the status API ONLY: never returned to a caller as its reason */
    char call_err[ERR_MAX];           /* reason of the operation that holds the io lock (reset when it is taken); st guards it */
    SemaphoreHandle_t fin_mx;         /* guards the "finish linking" attempt below (static mutex) */
    StaticSemaphore_t fin_buf;
    svc_fin_state_t fin_state;        /* lock order: fin_mx, then st */
    uint32_t fin_id;                  /* id of the current attempt (bumped by every services_auth_finish) */
    esp_err_t fin_result;
    char fin_err[ERR_MAX];            /* result of the attempt, valid when fin_state == SVC_FIN_DONE */
    char verifier[VERIFIER_MAX];
    char state[32];
    int64_t pending_us;               /* 0 = no authorization pending */
    int64_t op_deadline_us;           /* absolute deadline of the operation holding the io lock (0 = none); st guards it */
} rt_t;

static rt_t s_rt[SVC_MAX_SERVICES];
static bool s_inited;
static volatile bool s_net_ready;   /* the device has an IP (services_set_network_ready) */

void services_set_network_ready(bool ready) { s_net_ready = ready; }
bool services_network_ready(void) { return s_net_ready; }

static rt_t *rt_of(const svc_service_t *s)
{
    int i = svc_index(s);
    return i >= 0 ? &s_rt[i] : NULL;
}

#define ST_LOCK(r)   xSemaphoreTake((r)->st, portMAX_DELAY)
#define ST_UNLOCK(r) xSemaphoreGive((r)->st)

/* ---------------------------------------------------------------- errors / locks */

/* Two texts: last_err is what the status API shows (whoever failed last); call_err is the reason of the operation that currently
 * holds the io lock. Callers get their reason from call_err (svc_op_error), which no other operation can write while they hold
 * the lock, never from last_err. */
void svc_set_error(const svc_service_t *s, const char *msg)
{
    rt_t *r = rt_of(s);
    if (r) {
        ST_LOCK(r);
        svc_utf8_copy(r->last_err, sizeof(r->last_err), msg);
        svc_utf8_copy(r->call_err, sizeof(r->call_err), msg);
        ST_UNLOCK(r);
    }
    ESP_LOGW(TAG, "%s: %s", s ? s->id : "?", msg);
}

void svc_clear_error(const svc_service_t *s)
{
    rt_t *r = rt_of(s);
    if (r) {
        ST_LOCK(r);
        r->last_err[0] = 0;
        r->call_err[0] = 0;
        ST_UNLOCK(r);
    }
}

void svc_op_error(const svc_service_t *s, char *out, size_t len)
{
    rt_t *r = rt_of(s);
    if (!out || !len) {
        return;
    }
    out[0] = 0;
    if (r) {
        ST_LOCK(r);
        svc_utf8_copy(out, len, r->call_err);
        ST_UNLOCK(r);
    }
}

void svc_last_error(const svc_service_t *s, char *out, size_t len)
{
    rt_t *r = rt_of(s);
    if (!out || !len) {
        return;
    }
    out[0] = 0;
    if (r) {
        ST_LOCK(r);
        svc_utf8_copy(out, len, r->last_err);
        ST_UNLOCK(r);
    }
}

esp_err_t svc_io_lock(const svc_service_t *s, uint32_t wait_ms)
{
    rt_t *r = rt_of(s);
    if (!r || xSemaphoreTake(r->io, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;   /* no error text is written: the shared slot belongs to the operation that holds the lock */
    }
    ST_LOCK(r);
    r->call_err[0] = 0;   /* a new operation: its reason starts empty */
    ST_UNLOCK(r);
    return ESP_OK;
}

void svc_io_unlock(const svc_service_t *s)
{
    rt_t *r = rt_of(s);
    if (r) {
        xSemaphoreGive(r->io);
    }
}

/* ---------------------------------------------------------------- NVS */

static esp_err_t nvs_put(const rt_t *r, const char *key, const char *val)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(r->ns, NVS_READWRITE, &h);
    if (e != ESP_OK) {
        return e;
    }
    e = (val && val[0]) ? nvs_set_str(h, key, val) : nvs_erase_key(h, key);
    if (e == ESP_ERR_NVS_NOT_FOUND) {
        e = ESP_OK;
    }
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e;
}

/* The refresh token is stored bound to the client id that issued it ("1:<client_id>:<token>", see svc_refresh_pack): NVS cannot
 * commit two keys atomically, so a crash between a client id change and the token erase must not leave a usable stale token. */
static esp_err_t refresh_put(const rt_t *r, const char *token)
{
    if (!token || !token[0]) {
        return nvs_put(r, NVS_KEY_REFRESH, NULL);
    }
    char rec[SVC_CLIENT_ID_MAX + 2 + REFRESH_MAX + 1];
    if (!svc_refresh_pack(r->client_id, token, rec, sizeof(rec))) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t e = nvs_put(r, NVS_KEY_REFRESH, rec);
    memset(rec, 0, sizeof(rec));
    return e;
}

static void nvs_load(const rt_t *r, const char *key, char *out, size_t cap)
{
    out[0] = 0;
    nvs_handle_t h;
    if (nvs_open(r->ns, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    size_t n = cap;
    if (nvs_get_str(h, key, out, &n) != ESP_OK) {
        out[0] = 0;
    }
    nvs_close(h);
}

/* ---------------------------------------------------------------- crypto (PSA; mbedtls 3.6 and 4.x) */

static bool rand_bytes(uint8_t *b, size_t n)
{
    return psa_crypto_init() == PSA_SUCCESS && psa_generate_random(b, n) == PSA_SUCCESS;
}

static bool sha256(const uint8_t *in, size_t n, uint8_t out[32])
{
    size_t ol = 0;
    return psa_crypto_init() == PSA_SUCCESS && psa_hash_compute(PSA_ALG_SHA_256, in, n, out, 32, &ol) == PSA_SUCCESS && ol == 32;
}

/* ---------------------------------------------------------------- HTTP */

void svc_resp_free(svc_resp_t *r)
{
    free(r->body);
    r->body = NULL;
}

/* ---- svc_http: a hard total deadline ---------------------------------------------------------------------------------
 * esp_http_client_open()/fetch_headers()/read() loop over recv() internally, each recv() with the full socket timeout, so a
 * server that drips a byte per timeout keeps ONE library call running far beyond any deadline, and a single call cannot be
 * aborted from another task. Same technique as net.http (script_host_esp.c): the request runs on a short-lived helper task and
 * the caller (which holds the service's io lock) waits for it with a hard deadline. At the deadline the job is marked
 * abandoned and the caller returns ESP_ERR_TIMEOUT at once, releasing the io lock; the helper stops by itself (it checks the
 * flag between phases and between small reads, and every socket timeout is capped by the time left) and frees everything it
 * owns, including the connection. The job is reference counted and owns copies of all request data (the token is wiped on free).
 * Bound: one svc_http() returns within HTTP_TOTAL_MS (+ scheduling jitter) whatever the server does. */

#define HTTP_TASK_STACK   12288
#define HTTP_MAX_INFLIGHT 4    /* helpers alive at once: an API call and a picture, and one each still draining a timed-out request */
#define HTTP_READ_UNIT    64   /* bytes per esp_http_client_read(): one call cannot drip for long, the abandon flag is seen soon */

static int s_http_inflight;

enum { HJOB_RUNNING = 0, HJOB_DONE = 1, HJOB_ABANDONED = 2 };

typedef struct {
    int refs, state;
    SemaphoreHandle_t done;
    esp_http_client_method_t method;
    char *url, *auth, *ctype, *body;   /* owned copies (auth: "Bearer <token>") */
    int64_t t0_us;
    int total_ms;
    size_t cap;                        /* largest body accepted (BODY_MAX, or the caller's limit for binary downloads) */
    esp_err_t e;
    int status, retry_after, connect_ms;
    char *rbody;
    size_t rlen;
} hjob_t;

static void hjob_release(hjob_t *j)
{
    if (__atomic_sub_fetch(&j->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        if (j->auth) {
            memset(j->auth, 0, strlen(j->auth));
        }
        if (j->body) {
            memset(j->body, 0, strlen(j->body));   /* may hold the authorization code / refresh token */
        }
        free(j->url);
        free(j->auth);
        free(j->ctype);
        free(j->body);
        free(j->rbody);
        if (j->done) {
            vSemaphoreDelete(j->done);
        }
        free(j);
    }
}

/* Budget of the next socket operation: min(HTTP_TIMEOUT_MS, time left of the whole request); 0 = deadline passed / abandoned. */
static int hjob_left_ms(hjob_t *j)
{
    if (__atomic_load_n(&j->state, __ATOMIC_ACQUIRE) == HJOB_ABANDONED) {
        return 0;
    }
    return svc_time_left_ms(j->t0_us, esp_timer_get_time(), j->total_ms, HTTP_TIMEOUT_MS);
}

/* esp_http_client_get_header() only reads the REQUEST headers: the response's Retry-After has to be captured here. */
static esp_err_t resp_event(esp_http_client_event_t *ev)
{
    if (ev->event_id == HTTP_EVENT_ON_HEADER && ev->user_data && ev->header_key && ev->header_value &&
        strcasecmp(ev->header_key, "Retry-After") == 0) {
        ((hjob_t *)ev->user_data)->retry_after = svc_parse_retry_after(ev->header_value);   /* -1: unknown */
    }
    return ESP_OK;
}

/* Connections that stay open for the next request to the same host. Connecting (DNS, TCP, TLS with its certificate) takes several times as long
 * as a small answer, and a list that nobody looked at yet needs up to three requests until its picture is there. When the server has closed the
 * connection meanwhile, a GET or PUT is simply sent again (svc_http_again()). A POST ("next track") must never be: it only takes a connection
 * that was just used, and fails when that one is gone after all. */
#define KEEP_MAX     4             /* the API, oEmbed and the two or three hosts of the pictures */
#define KEEP_IDLE_US (40 * 1000000LL)          /* longer than the state of a paused player is not asked for (SPOTIFY_POLL_IDLE_MS) */
#define KEEP_IDLE_POST_US (10 * 1000000LL)
typedef struct {
    esp_http_client_handle_t c;    /* NULL = free */
    char host[SVC_HOST_MAX];
    int64_t since_us;
} keep_t;
static keep_t s_keep[KEEP_MAX];
static portMUX_TYPE s_keep_mux = portMUX_INITIALIZER_UNLOCKED;

/* An open connection to host for the caller alone, or NULL. max_idle_us: not one that rests longer. */
static esp_http_client_handle_t keep_take(const char *host, int64_t max_idle_us)
{
    esp_http_client_handle_t c = NULL, old[KEEP_MAX] = { 0 };   /* old: of any host, nobody used them for a while */
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_keep_mux);
    for (int i = 0; i < KEEP_MAX; i++) {
        if (s_keep[i].c && now - s_keep[i].since_us >= KEEP_IDLE_US) {
            old[i] = s_keep[i].c;
            s_keep[i].c = NULL;
        } else if (!c && s_keep[i].c && !strcmp(s_keep[i].host, host) && now - s_keep[i].since_us < max_idle_us) {
            c = s_keep[i].c;
            s_keep[i].c = NULL;
        }
    }
    portEXIT_CRITICAL(&s_keep_mux);
    for (int i = 0; i < KEEP_MAX; i++) {
        if (old[i]) {
            esp_http_client_cleanup(old[i]);
        }
    }
    return c;
}

static void keep_put(const char *host, esp_http_client_handle_t c)
{
    esp_http_client_set_user_data(c, NULL);
    esp_http_client_delete_header(c, "Authorization");
    esp_http_client_delete_header(c, "Content-Type");
    esp_http_client_delete_header(c, "Content-Length");
    portENTER_CRITICAL(&s_keep_mux);
    keep_t *k = &s_keep[0];
    for (int i = 0; i < KEEP_MAX && k->c; i++) {
        if (!s_keep[i].c || s_keep[i].since_us < k->since_us) {
            k = &s_keep[i];
        }
    }
    esp_http_client_handle_t old = k->c;
    k->c = c;
    k->since_us = esp_timer_get_time();
    memcpy(k->host, host, sizeof(k->host));
    portEXIT_CRITICAL(&s_keep_mux);
    if (old) {
        esp_http_client_cleanup(old);
    }
}

/* The request on c, which is new, or (kept) open since the last one. The answer has been read to its end when this returns ESP_OK. */
static esp_err_t http_exchange(hjob_t *j, esp_http_client_handle_t c, bool kept)
{
    esp_err_t e = ESP_OK;
    if (j->auth) {
        e = esp_http_client_set_header(c, "Authorization", j->auth);
    }
    if (e == ESP_OK && j->ctype) {
        e = esp_http_client_set_header(c, "Content-Type", j->ctype);
    }
    int blen = j->body ? (int)strlen(j->body) : 0;
    int left = e == ESP_OK ? hjob_left_ms(j) : 0;
    if (e == ESP_OK) {
        if (!left) {
            e = ESP_ERR_TIMEOUT;
        } else {
            esp_http_client_set_timeout_ms(c, left);
            /* blen == 0 sends "Content-Length: 0" for PUT/POST, which Spotify requires */
            if (kept) {   /* esp_http_client_open() would connect again */
                e = esp_http_client_prepare(c);
                e = e == ESP_OK ? esp_http_client_request_send(c, blen) : e;
                j->connect_ms = -1;
            } else {
                const int64_t t0 = esp_timer_get_time();
                e = esp_http_client_open(c, blen);
                j->connect_ms = (int)((esp_timer_get_time() - t0) / 1000);
            }
        }
    }
    if (e == ESP_OK && blen && esp_http_client_write(c, j->body, blen) != blen) {
        e = ESP_FAIL;
    }
    if (e == ESP_OK) {
        left = hjob_left_ms(j);
        if (!left) {
            e = ESP_ERR_TIMEOUT;
        } else {
            esp_http_client_set_timeout_ms(c, left);
            if (esp_http_client_fetch_headers(c) < 0) {
                e = ESP_FAIL;
            }
        }
    }
    size_t n = 0;
    if (e == ESP_OK) {
        j->status = esp_http_client_get_status_code(c);
        j->rbody = malloc(j->cap + 1);
        if (!j->rbody) {
            e = ESP_ERR_NO_MEM;
        }
    }
    while (e == ESP_OK && n < j->cap) {
        left = hjob_left_ms(j);
        if (!left) {
            e = ESP_ERR_TIMEOUT;   /* overall deadline: the per-socket timeout alone lets a slow trickle go on forever */
            break;
        }
        esp_http_client_set_timeout_ms(c, left);
        size_t want = j->cap - n;
        int got = esp_http_client_read(c, j->rbody + n, (int)(want < HTTP_READ_UNIT ? want : HTTP_READ_UNIT));
        if (got < 0) {
            e = ESP_FAIL;
        } else if (got == 0) {
            if (!esp_http_client_is_complete_data_received(c)) {
                e = ESP_FAIL;   /* the connection ended before the announced / chunked body was complete */
            }
            break;
        } else {
            n += (size_t)got;
        }
    }
    if (e == ESP_OK && n == j->cap) {
        char extra;
        left = hjob_left_ms(j);
        if (!left) {
            e = ESP_ERR_TIMEOUT;
        } else {
            esp_http_client_set_timeout_ms(c, left);
            int t = svc_body_tail(esp_http_client_read(c, &extra, 1));
            e = t > 0 ? ESP_ERR_INVALID_SIZE   /* longer than we are willing to buffer */
                      : (t < 0 || !esp_http_client_is_complete_data_received(c) ? ESP_FAIL : ESP_OK);   /* a failed / timed out read: incomplete */
        }
    }
    if (e == ESP_OK) {
        j->rbody[n] = 0;
        j->rlen = n;
    } else {
        free(j->rbody);
        j->rbody = NULL;
    }
    return e;
}

static void http_run(hjob_t *j)
{
    char host[SVC_HOST_MAX];
    const bool post = j->method == HTTP_METHOD_POST;
    const bool keep = !(post && !j->auth) && svc_url_host(j->url, host, sizeof(host));   /* not for the tokens: once an hour */
    esp_http_client_handle_t c = keep ? keep_take(host, post ? KEEP_IDLE_POST_US : KEEP_IDLE_US) : NULL;
    if (c) {
        const int64_t t0 = esp_timer_get_time();
        esp_http_client_set_user_data(c, j);
        esp_http_client_set_method(c, j->method);
        j->e = esp_http_client_set_url(c, j->url);
        j->e = j->e == ESP_OK ? http_exchange(j, c, true) : j->e;
        if (j->e != ESP_OK) {
            esp_http_client_cleanup(c);
            c = NULL;
            if (!svc_http_again(post, j->body != NULL, j->status, (int)((esp_timer_get_time() - t0) / 1000), HTTP_TIMEOUT_MS)) {
                return;
            }
        }
    }
    if (!c) {
        esp_http_client_config_t cfg = {
            .url = j->url,
            .method = j->method,
            .timeout_ms = HTTP_TIMEOUT_MS,
            .buffer_size = 2048,
            .buffer_size_tx = 1536,   /* URL + "Authorization: Bearer <~300 chars>" must fit */
            .crt_bundle_attach = esp_crt_bundle_attach,
            .event_handler = resp_event,
            .user_data = j,
        };
        c = esp_http_client_init(&cfg);
        j->e = c ? http_exchange(j, c, false) : ESP_ERR_NO_MEM;
    }
    if (!c) {
        return;
    }
    if (keep && j->e == ESP_OK && esp_http_client_is_persistent_connection(c)) {
        keep_put(host, c);
    } else {
        esp_http_client_cleanup(c);   /* closes it, too */
    }
}

static void http_task(void *arg)
{
    hjob_t *j = arg;
    http_run(j);
    int expect = HJOB_RUNNING;
    if (__atomic_compare_exchange_n(&j->state, &expect, HJOB_DONE, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        xSemaphoreGive(j->done);
    }   /* else: the caller gave up; nobody wants the result */
    hjob_release(j);
    __atomic_sub_fetch(&s_http_inflight, 1, __ATOMIC_ACQ_REL);
    vTaskDelete(NULL);
}

static char *dup_or_null(const char *s)
{
    return s ? strdup(s) : NULL;
}

/* One request that must be over at deadline_us (absolute esp_timer time), whatever the server does. */
static esp_err_t http_do_cap(svc_http_method_t m, const char *url, const char *bearer, const char *ctype, const char *body,
                             svc_resp_t *r, int64_t deadline_us, size_t cap)
{
    static const esp_http_client_method_t METHODS[] = { HTTP_METHOD_GET, HTTP_METHOD_POST, HTTP_METHOD_PUT };
    memset(r, 0, sizeof(*r));
    int64_t now = esp_timer_get_time();
    int total_ms = deadline_us > now ? (int)((deadline_us - now) / 1000) : 0;
    if (total_ms <= 0) {
        return ESP_ERR_TIMEOUT;
    }
    if (__atomic_add_fetch(&s_http_inflight, 1, __ATOMIC_ACQ_REL) > HTTP_MAX_INFLIGHT) {
        __atomic_sub_fetch(&s_http_inflight, 1, __ATOMIC_ACQ_REL);   /* earlier requests are still draining */
        return ESP_ERR_INVALID_STATE;
    }
    hjob_t *j = calloc(1, sizeof(*j));
    if (!j) {
        __atomic_sub_fetch(&s_http_inflight, 1, __ATOMIC_ACQ_REL);
        return ESP_ERR_NO_MEM;
    }
    j->refs = 2;   /* caller + helper */
    j->retry_after = -1;
    j->method = METHODS[m];
    j->t0_us = now;
    j->total_ms = total_ms;
    j->cap = cap;
    j->url = strdup(url);
    if (bearer) {
        size_t n = strlen(bearer) + 8;
        j->auth = malloc(n);
        if (j->auth) {
            snprintf(j->auth, n, "Bearer %s", bearer);
        }
    }
    j->ctype = dup_or_null(ctype);
    j->body = dup_or_null(body);
    j->done = xSemaphoreCreateBinary();
    if (!j->url || (bearer && !j->auth) || (ctype && !j->ctype) || (body && !j->body) || !j->done ||
        xTaskCreate(http_task, "svc_http", HTTP_TASK_STACK, j, 4, NULL) != pdPASS) {
        j->refs = 1;   /* the helper never started */
        hjob_release(j);
        __atomic_sub_fetch(&s_http_inflight, 1, __ATOMIC_ACQ_REL);
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(j->done, pdMS_TO_TICKS(total_ms));
    esp_err_t e;
    int expect = HJOB_RUNNING;
    if (__atomic_compare_exchange_n(&j->state, &expect, HJOB_ABANDONED, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        e = ESP_ERR_TIMEOUT;   /* the helper ends by itself and frees the job */
    } else {
        e = j->e;
        if (e == ESP_OK) {
            r->status = j->status;
            r->retry_after = j->retry_after;
            r->connect_ms = j->connect_ms;
            r->body = j->rbody;   /* ownership moves to the caller */
            r->len = j->rlen;
            j->rbody = NULL;
        }
    }
    hjob_release(j);
    return e;
}

static esp_err_t http_do(svc_http_method_t m, const char *url, const char *bearer, const char *ctype, const char *body,
                         svc_resp_t *r, int64_t deadline_us)
{
    return http_do_cap(m, url, bearer, ctype, body, r, deadline_us, BODY_MAX);
}

esp_err_t svc_http_get_limited(const char *url, size_t max_bytes, int64_t deadline_us, svc_resp_t *r)
{
    if (!url || !r || max_bytes == 0 || max_bytes > SVC_HTTP_LIMITED_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    int64_t cap_deadline = esp_timer_get_time() + (int64_t)HTTP_TOTAL_MS * 1000;
    return http_do_cap(SVC_HTTP_GET, url, NULL, NULL, NULL, r, deadline_us > 0 && deadline_us < cap_deadline ? deadline_us : cap_deadline,
                       max_bytes);
}

esp_err_t svc_http(svc_http_method_t m, const char *url, const char *bearer, const char *ctype, const char *body, svc_resp_t *r)
{
    return http_do(m, url, bearer, ctype, body, r, esp_timer_get_time() + (int64_t)HTTP_TOTAL_MS * 1000);
}

/* ---------------------------------------------------------------- tokens */

/* Store the tokens of a successful token endpoint answer (refresh may be empty = not rotated). linking: a first link, which
 * is only taken over when the NVS write succeeded (the previous state stays untouched otherwise). A rotated token of an
 * existing link is used from RAM even when the write fails, and the write is retried (refresh_dirty, see token_get). */
static esp_err_t store_tokens(rt_t *r, const char *access, const char *refresh, int expires_in, uint32_t gen, uint32_t attempt, bool linking)
{
    esp_err_t e = ESP_OK;
    ST_LOCK(r);
    if (gen != r->gen || (linking && attempt != r->attempt)) {   /* unlinked / client_id changed / newer authorization (checked under this same lock) */
        ST_UNLOCK(r);
        return ESP_ERR_INVALID_STATE;
    }
    if (refresh && refresh[0] && (linking || strcmp(refresh, r->refresh) != 0)) {   /* new link or refresh-token rotation */
        e = refresh_put(r, refresh);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "storing the refresh token failed: %s", esp_err_to_name(e));
        }
        if (e == ESP_OK || !linking) {
            strlcpy(r->refresh, refresh, sizeof(r->refresh));
            r->refresh_dirty = e != ESP_OK;
            r->unlink_pending = false;
        } else {
            ST_UNLOCK(r);
            return e;   /* not linked: nothing persisted, nothing changed */
        }
    }
    strlcpy(r->access, access, sizeof(r->access));
    r->access_exp_us = esp_timer_get_time() + (int64_t)expires_in * 1000000LL;
    if (linking) {
        r->gen++;   /* a (re-)authorization may be another account: whatever the service cached for the old link is stale */
    }
    ST_UNLOCK(r);
    return e;
}

/* Answer of the token endpoint to a user-facing error text. */
static void token_error(const svc_service_t *s, const svc_resp_t *resp, bool linking)
{
    char reason[64], r40[41];
    svc_parse_api_error(resp->body, reason, sizeof(reason));
    svc_utf8_copy(r40, sizeof(r40), reason);   /* cut at a character boundary (%.40s could leave half a character) */
    char msg[ERR_MAX];
    if (resp->status == 400 && (!strncmp(reason, "Invalid refresh token", 21) || !strncmp(reason, "Refresh token revoked", 21))) {
        snprintf(msg, sizeof(msg), "%s の連携が失効しました。「連携」タブから再連携してください", s->name);
    } else if (resp->status == 400 && linking) {
        snprintf(msg, sizeof(msg), "コードが無効か期限切れです。「認可を開始」からやり直してください (%s)", r40);
    } else if (resp->status == 400 || resp->status == 401) {
        snprintf(msg, sizeof(msg), "Client ID が正しくないか連携が無効です (HTTP %d %s)", resp->status, r40);
    } else if (resp->status == 429) {
        char wait[48];
        svc_retry_after_text(resp->retry_after, wait, sizeof(wait));
        snprintf(msg, sizeof(msg), "%s のレート制限中です (%s)", s->name, wait);
    } else {
        snprintf(msg, sizeof(msg), "トークン取得に失敗 (HTTP %d %s)", resp->status, r40);
    }
    svc_set_error(s, msg);
}

/* Scratch buffers of the token calls live on the heap: the actions worker stack also has to hold the TLS handshake. */
typedef struct {
    char form[SVC_INPUT_MAX * 3 + 640];   /* code (<= 1024 chars, worst case %XX each) + verifier + client_id + fixed keys */
    char code[SVC_INPUT_MAX + 1];
    char access[ACCESS_MAX];
    char refresh[REFRESH_MAX];
    char refresh_new[REFRESH_MAX];
} tokbuf_t;

static void tokbuf_free(tokbuf_t *t)
{
    if (t) {
        memset(t, 0, sizeof(*t));   /* tokens / code / verifier-derived data */
        free(t);
    }
}

/* Copy a valid access token into bearer, refreshing it first when needed (or when force). io lock held. */
static esp_err_t token_get(const svc_service_t *s, rt_t *r, char *bearer, size_t cap, bool force, int64_t deadline_us,
                           int *paused)
{
    char cid[SVC_CLIENT_ID_MAX + 1];
    ST_LOCK(r);
    if (r->refresh_dirty && r->refresh[0] && refresh_put(r, r->refresh) == ESP_OK) {
        r->refresh_dirty = false;   /* a rotated token that could not be written earlier is persisted now */
    }
    if (!force && r->access[0] && esp_timer_get_time() + ACCESS_MARGIN_US < r->access_exp_us) {
        strlcpy(bearer, r->access, cap);
        ST_UNLOCK(r);
        return ESP_OK;
    }
    strlcpy(cid, r->client_id, sizeof(cid));
    bool have_refresh = r->refresh[0] != 0;
    bool unlinking = r->unlink_pending;
    uint32_t gen = r->gen;
    ST_UNLOCK(r);
    char msg[ERR_MAX];
    if (!s_net_ready) {
        return ESP_ERR_INVALID_STATE;   /* no IP yet: quiet (no error text); callers are gated on services_network_ready() */
    }
    if (unlinking) {
        svc_set_error(s, "連携の解除を保存できていません。再起動すると連携が戻るので、「連携」タブで解除をやり直してください");
        return ESP_ERR_INVALID_STATE;
    }
    if (!cid[0]) {
        snprintf(msg, sizeof(msg), "Client ID が未設定です。Web UI の「連携」タブで %s の Client ID を設定してください", s->name);
        svc_set_error(s, msg);
        return ESP_ERR_INVALID_STATE;
    }
    if (!have_refresh) {
        snprintf(msg, sizeof(msg), "%s に未連携です。Web UI の「連携」タブから連携してください", s->name);
        svc_set_error(s, msg);
        return ESP_ERR_INVALID_STATE;
    }
    tokbuf_t *t = calloc(1, sizeof(*t));
    if (!t) {
        svc_set_error(s, "メモリ不足です");
        return ESP_ERR_NO_MEM;
    }
    ST_LOCK(r);
    strlcpy(t->refresh, r->refresh, sizeof(t->refresh));
    ST_UNLOCK(r);
    esp_err_t e = ESP_ERR_INVALID_SIZE;
    svc_resp_t resp;
    if (svc_build_token_form_refresh(cid, t->refresh, t->form, sizeof(t->form)) < 0) {
        svc_set_error(s, "内部エラー: フォームが大きすぎます");
        goto out;
    }
    e = http_do(SVC_HTTP_POST, s->oauth->token_url, NULL, "application/x-www-form-urlencoded", t->form, &resp, deadline_us);
    if (e != ESP_OK) {
        svc_set_error(s, "認証サーバーに接続できません (ネットワーク / TLS を確認)");
        goto out;
    }
    int expires = 3600;
    if (resp.status != 200 || !svc_parse_token(resp.body, t->access, sizeof(t->access), t->refresh_new, sizeof(t->refresh_new), &expires)) {
        token_error(s, &resp, false);
        e = resp.status == 429 ? ESP_FAIL : ESP_ERR_INVALID_STATE;
        if (resp.status == 429) {
            *paused = resp.retry_after;
        }
        svc_resp_free(&resp);
        goto out;
    }
    svc_resp_free(&resp);
    e = store_tokens(r, t->access, t->refresh_new, expires, gen, 0, false);
    if (e == ESP_ERR_INVALID_STATE) {
        goto out;   /* unlinked while the request was in flight */
    }
    /* any other failure only means a rotated refresh token could not be persisted: the access token is still usable */
    strlcpy(bearer, t->access, cap);
    e = ESP_OK;
out:
    tokbuf_free(t);
    return e;
}

esp_err_t svc_api_call(const svc_service_t *s, svc_http_method_t m, const char *url, const char *ctype, const char *body,
                       svc_resp_t *resp)
{
    rt_t *r = rt_of(s);
    memset(resp, 0, sizeof(*resp));
    if (!r || s->auth != SVC_AUTH_OAUTH_PKCE) {
        return ESP_ERR_INVALID_STATE;
    }
    char bearer[ACCESS_MAX];
    /* ONE deadline for the whole call (token refresh + request + the refresh / retry after a 401): the io lock is held for at
     * most HTTP_TOTAL_MS per svc_api_call, not per request */
    int64_t deadline_us = esp_timer_get_time() + (int64_t)HTTP_TOTAL_MS * 1000;
    ST_LOCK(r);
    int64_t op_dl = r->op_deadline_us;   /* the caller's own deadline (script task): no request is started after it */
    ST_UNLOCK(r);
    if (op_dl && op_dl < deadline_us) {
        deadline_us = op_dl;
    }
    int paused = -2;   /* Retry-After of the server that gives out the tokens */
    esp_err_t e = token_get(s, r, bearer, sizeof(bearer), false, deadline_us, &paused);
    for (int attempt = 0; e == ESP_OK; attempt++) {
        e = http_do(m, url, bearer, ctype, body, resp, deadline_us);
        if (e != ESP_OK) {
            svc_set_error(s, e == ESP_ERR_INVALID_SIZE ? "応答が大きすぎます"
                                                       : "サーバーに接続できません (ネットワーク / TLS を確認 / 時間切れ)");
            break;
        }
        if (resp->status == 401 && attempt == 0) {   /* access token expired early / revoked: refresh once */
            svc_resp_free(resp);
            e = token_get(s, r, bearer, sizeof(bearer), true, deadline_us, &paused);
            continue;
        }
        break;
    }
    memset(bearer, 0, sizeof(bearer));
    if (e != ESP_OK && paused != -2) {
        *resp = (svc_resp_t){ .status = 429, .retry_after = paused };   /* no body */
    }
    return e;
}

/* ---------------------------------------------------------------- linking */

#define FIN_LOCK(r)   xSemaphoreTake((r)->fin_mx, portMAX_DELAY)
#define FIN_UNLOCK(r) xSemaphoreGive((r)->fin_mx)

/* Record the final result of attempt id (fin_mx held) unless the waiter already abandoned it / it was already recorded. */
static void fin_record_locked(rt_t *r, uint32_t id, esp_err_t e)
{
    if (r->fin_id != id || r->fin_state != SVC_FIN_WAITING) {
        return;
    }
    r->fin_result = e;
    r->fin_err[0] = 0;
    if (e != ESP_OK) {
        ST_LOCK(r);
        svc_utf8_copy(r->fin_err, sizeof(r->fin_err), r->call_err);   /* this worker's own reason (it holds the io lock) */
        ST_UNLOCK(r);
    }
    r->fin_state = SVC_FIN_DONE;
}

/* True while attempt id is still the current, waited-for one (a superseded / abandoned job must not start the token exchange). */
static bool fin_still_waiting(rt_t *r, uint32_t id)
{
    FIN_LOCK(r);
    bool w = r->fin_id == id && r->fin_state == SVC_FIN_WAITING;
    FIN_UNLOCK(r);
    return w;
}

/* Runs on the actions worker (op "_link"), io lock held. fin_id: the attempt this worker serves (see services_auth_finish);
 * gen / attempt: the link generation and authorization attempt captured when the job was queued. */
static esp_err_t do_link(const svc_service_t *s, rt_t *r, const char *input, int64_t deadline_us, uint32_t fin_id, uint32_t gen,
                         uint32_t attempt)
{
    char cid[SVC_CLIENT_ID_MAX + 1], verifier[VERIFIER_MAX], state[32];
    ST_LOCK(r);
    bool pending = r->pending_us && esp_timer_get_time() - r->pending_us < PENDING_MAX_US;
    strlcpy(cid, r->client_id, sizeof(cid));
    strlcpy(verifier, r->verifier, sizeof(verifier));
    strlcpy(state, r->state, sizeof(state));
    bool same = gen == r->gen && attempt == r->attempt;   /* an authorization / unlink / client id change since the job was queued */
    ST_UNLOCK(r);
    esp_err_t e = ESP_ERR_INVALID_STATE;
    tokbuf_t *t = NULL;
    if (!same) {
        svc_set_error(s, "連携中に設定が変更されたか、新しい認可が開始されました。やり直してください");
        goto out;
    }
    if (deadline_us && esp_timer_get_time() > deadline_us) {   /* the Web UI already gave up waiting (504) */
        svc_set_error(s, "通信が時間内に終わりませんでした。「認可を開始」からやり直してください");
        e = ESP_ERR_TIMEOUT;
        goto out;
    }
    if (!cid[0]) {
        svc_set_error(s, "Client ID が未設定です");
        goto out;
    }
    if (!pending) {
        svc_set_error(s, "認可が開始されていないか期限切れです。先に「認可を開始」を押してください");
        goto out;
    }
    t = calloc(1, sizeof(*t));
    if (!t) {
        svc_set_error(s, "メモリ不足です");
        e = ESP_ERR_NO_MEM;
        goto out;
    }
    char perr[ERR_MAX];
    if (!svc_parse_redirect_input(input, state, t->code, sizeof(t->code), perr, sizeof(perr))) {
        svc_set_error(s, perr);
        e = ESP_ERR_INVALID_ARG;
        goto out;
    }
    if (svc_build_token_form_code(s->oauth, cid, t->code, verifier, t->form, sizeof(t->form)) < 0) {
        svc_set_error(s, "内部エラー: フォームが大きすぎます");
        e = ESP_ERR_INVALID_SIZE;
        goto out;
    }
    svc_resp_t resp;
    /* the exchange gets what is left of the waiter's deadline (not a fresh HTTP_TOTAL_MS): after a 504 it must not hold the io lock */
    int64_t http_deadline = esp_timer_get_time() + (int64_t)HTTP_TOTAL_MS * 1000;
    if (deadline_us && deadline_us < http_deadline) {
        http_deadline = deadline_us;
    }
    e = http_do(SVC_HTTP_POST, s->oauth->token_url, NULL, "application/x-www-form-urlencoded", t->form, &resp, http_deadline);
    if (e != ESP_OK) {
        svc_set_error(s, "認証サーバーに接続できません (ネットワーク / TLS を確認)");
        goto out;
    }
    int expires = 3600;
    if (resp.status != 200 || !svc_parse_token(resp.body, t->access, sizeof(t->access), t->refresh_new, sizeof(t->refresh_new), &expires)) {
        token_error(s, &resp, true);
        svc_resp_free(&resp);
        e = ESP_FAIL;
        goto out;
    }
    svc_resp_free(&resp);
    if (!t->refresh_new[0]) {
        svc_set_error(s, "認証サーバーが refresh token を返しませんでした");
        e = ESP_FAIL;
        goto out;
    }
    /* Commit: under fin_mx the waiter can neither give up nor report a timeout, so "the UI said 504" and "the link was saved" cannot
     * both happen. The NVS write is bounded (tens of ms). A waiter that timed out earlier has marked the attempt abandoned. */
    FIN_LOCK(r);
    if (!svc_fin_may_commit(r->fin_state, r->fin_id, fin_id, esp_timer_get_time(), deadline_us)) {   /* late result: not saved */
        FIN_UNLOCK(r);
        svc_set_error(s, "通信が時間内に終わりませんでした。「認可を開始」からやり直してください");
        e = ESP_ERR_TIMEOUT;
        goto out;
    }
    {
        /* gen and attempt are checked inside store_tokens under the same st hold as the write */
        e = store_tokens(r, t->access, t->refresh_new, expires, gen, attempt, true);   /* NVS first: a failed write leaves everything as it was */
        if (e != ESP_OK) {
            svc_set_error(s, e == ESP_ERR_INVALID_STATE ? "連携中に設定が変更されたか、新しい認可が開始されました。やり直してください" : "連携を保存できませんでした。" NVS_KEEP_ADVICE);
        } else {
            ST_LOCK(r);
            if (attempt == r->attempt) {   /* (a newer authorization started meanwhile keeps its own verifier / state) */
                r->pending_us = 0;
                memset(r->verifier, 0, sizeof(r->verifier));
                memset(r->state, 0, sizeof(r->state));
            }
            ST_UNLOCK(r);
            svc_clear_error(s);
            ESP_LOGI(TAG, "%s: linked", s->id);
        }
    }
    fin_record_locked(r, fin_id, e);   /* the waiter sees exactly this result, even when its own wait has just timed out */
    FIN_UNLOCK(r);
out:
    memset(verifier, 0, sizeof(verifier));
    tokbuf_free(t);
    FIN_LOCK(r);
    fin_record_locked(r, fin_id, e);   /* no-op after a commit (already recorded) */
    FIN_UNLOCK(r);
    return e;
}

esp_err_t services_auth_finish(const svc_service_t *s, const char *input, uint32_t wait_ms, char *err, size_t err_len)
{
    if (err && err_len) {
        err[0] = 0;
    }
    if (!s || !rt_of(s) || s->auth != SVC_AUTH_OAUTH_PKCE) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!input || !input[0] || strlen(input) > SVC_INPUT_MAX + 64) {
        if (err && err_len) {
            strlcpy(err, "URL またはコードを貼り付けてください", err_len);
        }
        return ESP_ERR_INVALID_ARG;
    }
    rt_t *r = rt_of(s);
    ST_LOCK(r);
    r->last_err[0] = 0;   /* (status display only) */
    ST_UNLOCK(r);
    cJSON *a = cJSON_CreateObject();
    if (!a) {
        return ESP_ERR_NO_MEM;
    }
    /* New attempt: a previous one that is still queued / running is superseded (the worker refuses to commit it). */
    FIN_LOCK(r);
    uint32_t id = ++r->fin_id;
    r->fin_state = SVC_FIN_WAITING;
    r->fin_result = ESP_FAIL;
    r->fin_err[0] = 0;
    FIN_UNLOCK(r);
    cJSON_AddStringToObject(a, "type", "service");
    cJSON_AddStringToObject(a, "service", s->id);
    cJSON_AddStringToObject(a, "op", "_link");
    cJSON_AddStringToObject(a, "input", input);
    cJSON_AddNumberToObject(a, "fin_id", (double)id);
    ST_LOCK(r);
    uint32_t job_gen = r->gen, job_attempt = r->attempt;
    cJSON_AddNumberToObject(a, "gen", (double)job_gen);   /* the authorization this paste belongs to: captured now, not when the worker starts */
    cJSON_AddNumberToObject(a, "attempt", (double)job_attempt);
    ST_UNLOCK(r);
    /* the worker may keep going after a timeout here: the deadline and the attempt id travel with the job, and the worker commits
     * only while the attempt is still waited for (fin_mx), so a late result is never saved after a timeout was reported */
    cJSON_AddNumberToObject(a, "deadline_us", (double)(esp_timer_get_time() + (int64_t)wait_ms * 1000));
    esp_err_t e = actions_execute_bounded(a, wait_ms);   /* not validate()d: "_link" is internal */
    cJSON_Delete(a);
    /* Decide under the same mutex as the worker's commit: either the worker finished (its result is the truth, success included)
     * or this attempt is now abandoned and the worker will refuse to save. */
    char werr[ERR_MAX];
    FIN_LOCK(r);
    svc_fin_res_t res = svc_fin_resolve(r->fin_state, r->fin_id, id);
    if (res == SVC_FIN_RES_RESULT) {
        e = r->fin_result;
        strlcpy(werr, r->fin_err, sizeof(werr));
        if (e == ESP_ERR_TIMEOUT) {   /* the worker recorded the timeout first (e.g. http_do ran out of time before the request started): same 504 */
            ST_LOCK(r);
            if (r->gen == job_gen && r->attempt == job_attempt) {
                r->pending_us = 0;
                memset(r->verifier, 0, sizeof(r->verifier));
                memset(r->state, 0, sizeof(r->state));
            }
            ST_UNLOCK(r);
        }
    } else {
        werr[0] = 0;
        if (res == SVC_FIN_RES_SUPERSEDED) {
            e = ESP_ERR_INVALID_STATE;
            strlcpy(werr, "別の連携処理が開始されました。やり直してください", sizeof(werr));
        } else {
            r->fin_state = SVC_FIN_ABANDONED;
            ST_LOCK(r);
            /* the 504 discards THIS authorization (not a newer one / a saved link). A job that was never queued (queue full: 503,
             * "retry later") leaves it alone: the same URL can be pasted again. */
            if (e == ESP_ERR_TIMEOUT && r->gen == job_gen && r->attempt == job_attempt) {
                r->pending_us = 0;
                memset(r->verifier, 0, sizeof(r->verifier));
                memset(r->state, 0, sizeof(r->state));
            }
            ST_UNLOCK(r);
            if (e == ESP_OK) {
                e = ESP_ERR_TIMEOUT;   /* (not reachable: the worker records before it reports) */
            }
        }
    }
    FIN_UNLOCK(r);
    if (e != ESP_OK && err && err_len) {
        strlcpy(err, werr, err_len);
        if (!err[0]) {
            strlcpy(err, e == ESP_ERR_TIMEOUT ? "通信が時間内に終わりませんでした。「認可を開始」からやり直してください" : "連携に失敗しました", err_len);
        }
    }
    return e;
}

esp_err_t services_auth_start(const svc_service_t *s, char *url, size_t url_len, char *err, size_t err_len)
{
    rt_t *r = rt_of(s);
    if (!r || s->auth != SVC_AUTH_OAUTH_PKCE) {
        return ESP_ERR_INVALID_STATE;
    }
    char cid[SVC_CLIENT_ID_MAX + 1];
    ST_LOCK(r);
    strlcpy(cid, r->client_id, sizeof(cid));
    ST_UNLOCK(r);
    if (!cid[0]) {
        if (err && err_len) {
            strlcpy(err, "先に Client ID を設定してください", err_len);
        }
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t rnd[64], digest[32], srnd[16];
    char verifier[VERIFIER_MAX], challenge[48], state[32];
    bool ok = rand_bytes(rnd, sizeof(rnd)) && rand_bytes(srnd, sizeof(srnd)) &&
              svc_b64url(rnd, sizeof(rnd), verifier, sizeof(verifier)) > 0 && svc_verifier_valid(verifier) &&
              sha256((const uint8_t *)verifier, strlen(verifier), digest) &&
              svc_b64url(digest, sizeof(digest), challenge, sizeof(challenge)) > 0 &&
              svc_b64url(srnd, sizeof(srnd), state, sizeof(state)) > 0;
    memset(rnd, 0, sizeof(rnd));
    if (!ok || svc_build_authorize_url(s->oauth, cid, challenge, state, url, url_len) < 0) {
        memset(verifier, 0, sizeof(verifier));
        if (err && err_len) {
            strlcpy(err, "認可 URL を作成できませんでした", err_len);
        }
        return ESP_FAIL;
    }
    ST_LOCK(r);
    strlcpy(r->verifier, verifier, sizeof(r->verifier));
    strlcpy(r->state, state, sizeof(r->state));
    r->pending_us = esp_timer_get_time();
    r->attempt++;
    ST_UNLOCK(r);
    memset(verifier, 0, sizeof(verifier));
    return ESP_OK;
}

/* Drop tokens + pending authorization (st held). */
static void forget_link_locked(rt_t *r)
{
    r->gen++;
    r->attempt++;
    r->refresh[0] = 0;
    r->refresh_dirty = false;
    memset(r->access, 0, sizeof(r->access));
    r->access_exp_us = 0;
    r->pending_us = 0;
    memset(r->verifier, 0, sizeof(r->verifier));
    memset(r->state, 0, sizeof(r->state));
    r->last_err[0] = 0;
}

uint32_t services_link_gen(const svc_service_t *s)
{
    rt_t *r = rt_of(s);
    uint32_t g = 0;
    if (r) {
        ST_LOCK(r);
        g = r->gen;
        ST_UNLOCK(r);
    }
    return g;
}

/* The link stops working at once (stale exchanges / refreshes are blocked by gen), but it is only reported as removed when the
 * NVS delete succeeded: otherwise it would come back at the next boot. unlink_pending keeps that visible; retry to finish. */
esp_err_t services_unlink(const svc_service_t *s)
{
    rt_t *r = rt_of(s);
    if (!r) {
        return ESP_ERR_INVALID_ARG;
    }
    /* RAM drop, pending mark and NVS delete happen under one st hold (the delete is bounded, like the write in store_tokens): a
     * concurrent services_status() never sees "unlinked" before the delete has succeeded. */
    ST_LOCK(r);
    forget_link_locked(r);
    r->unlink_pending = true;
    esp_err_t e = nvs_put(r, NVS_KEY_REFRESH, NULL);
    r->unlink_pending = e != ESP_OK;
    ST_UNLOCK(r);
    return e;
}

esp_err_t services_set_client_id(const svc_service_t *s, const char *id, char *err, size_t err_len)
{
    rt_t *r = rt_of(s);
    if (!r || s->auth != SVC_AUTH_OAUTH_PKCE) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!id || (id[0] && !svc_client_id_valid(id))) {
        if (err && err_len) {
            strlcpy(err, "Client ID は英数字 8〜64 文字です", err_len);
        }
        return ESP_ERR_INVALID_ARG;
    }
    ST_LOCK(r);
    bool changed = strcmp(id, r->client_id) != 0;
    ST_UNLOCK(r);
    if (!changed) {
        return ESP_OK;
    }
    /* The client id is ONE key write: on failure the old client id and its link stay exactly as they were. The refresh token record
     * is bound to its client id, so even if the erase below never happens (crash / NVS error) the old token is not used again. */
    /* Order: erase the refresh record FIRST, then write the client id (all under one st hold, so a rotation cannot write a record in
     * between). No stale record bound to the old id can then survive a client id write, even when the id is later changed back
     * (a crash in between only loses the link). Any failure leaves the old client id and link as they were. */
    ST_LOCK(r);
    esp_err_t e = nvs_put(r, NVS_KEY_REFRESH, NULL);
    if (e == ESP_OK) {
        e = nvs_put(r, NVS_KEY_CLIENT, id);
        if (e != ESP_OK && r->refresh[0]) {
            /* best effort: put the record of the unchanged link back. If that fails too the link lives in RAM only: remember
             * to write it again (token_get retries refresh_dirty), so a later successful call persists it. */
            r->refresh_dirty = refresh_put(r, r->refresh) != ESP_OK;
        }
    }
    if (e != ESP_OK) {
        ST_UNLOCK(r);
        if (err && err_len) {
            strlcpy(err, "Client ID を保存できませんでした。" NVS_KEEP_ADVICE, err_len);
        }
        return e;
    }
    forget_link_locked(r);
    r->unlink_pending = false;
    strlcpy(r->client_id, id, sizeof(r->client_id));
    ST_UNLOCK(r);
    return ESP_OK;
}

esp_err_t services_export_secrets(const svc_service_t *s, svc_secrets_t *out)
{
    rt_t *r = rt_of(s);
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (!r || s->auth != SVC_AUTH_OAUTH_PKCE) {
        return ESP_ERR_INVALID_STATE;
    }
    ST_LOCK(r);
    strlcpy(out->client_id, r->client_id, sizeof(out->client_id));
    /* an unlink whose NVS delete failed is "linked" for the status, but its token is dropped from RAM: nothing to export then */
    strlcpy(out->refresh_token, r->refresh, sizeof(out->refresh_token));
    ST_UNLOCK(r);
    return ESP_OK;
}

esp_err_t services_import_secrets(const svc_service_t *s, const svc_secrets_t *in, char *err, size_t err_len)
{
    if (err && err_len) {
        err[0] = 0;
    }
    rt_t *r = rt_of(s);
    if (!r || !in || s->auth != SVC_AUTH_OAUTH_PKCE) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!svc_secrets_check(in, err, err_len)) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Same order as services_set_client_id(): erase the token record FIRST, then write the client id, all under one st hold (no
     * rotation can write a record in between), then the new token under the new client id. A failure before the client id write
     * keeps the old state (the old token record is put back best effort). */
    ST_LOCK(r);
    esp_err_t e = nvs_put(r, NVS_KEY_REFRESH, NULL);
    if (e == ESP_OK) {
        e = nvs_put(r, NVS_KEY_CLIENT, in->client_id);
        if (e != ESP_OK && r->refresh[0]) {
            r->refresh_dirty = refresh_put(r, r->refresh) != ESP_OK;    /* as in services_set_client_id() */
        }
    }
    if (e != ESP_OK) {
        ST_UNLOCK(r);
        if (err && err_len) {
            strlcpy(err, "連携情報を保存できませんでした。" NVS_KEEP_ADVICE, err_len);
        }
        return e;
    }
    forget_link_locked(r);   /* gen++: whatever the service cached for the old link (access token, lists) is stale */
    r->unlink_pending = false;
    strlcpy(r->client_id, in->client_id, sizeof(r->client_id));
    if (in->refresh_token[0]) {
        e = refresh_put(r, in->refresh_token);   /* uses the client id just set */
        if (e == ESP_OK) {
            strlcpy(r->refresh, in->refresh_token, sizeof(r->refresh));
        } else if (err && err_len) {
            strlcpy(err, "連携情報を保存できませんでした (Client ID だけ復元しました。連携は「連携」タブでやり直してください)。" NVS_KEEP_ADVICE, err_len);
        }
    }
    ST_UNLOCK(r);
    return e;
}

void services_status(const svc_service_t *s, svc_status_t *out)
{
    memset(out, 0, sizeof(*out));
    rt_t *r = rt_of(s);
    if (!r) {
        return;
    }
    ST_LOCK(r);
    out->linked = s->auth == SVC_AUTH_NONE || r->refresh[0] != 0 || r->unlink_pending;   /* unlink not yet persisted: still linked */
    out->unlink_pending = r->unlink_pending;
    out->not_saved = r->refresh_dirty && r->refresh[0] != 0;
    out->client_id_set = r->client_id[0] != 0;
    strlcpy(out->client_id, r->client_id, sizeof(out->client_id));
    out->auth_pending = r->pending_us && esp_timer_get_time() - r->pending_us < PENDING_MAX_US;
    svc_utf8_copy(out->last_error, sizeof(out->last_error), r->last_err);
    ST_UNLOCK(r);
}

cJSON *services_list_json(void)
{
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; arr && i < svc_count(); i++) {
        const svc_service_t *s = svc_at(i);
        cJSON *d = svc_describe(s);
        if (!d) {
            continue;
        }
        svc_status_t st;
        services_status(s, &st);
        cJSON *o = cJSON_AddObjectToObject(d, "status");
        if (o) {
            cJSON_AddBoolToObject(o, "linked", st.linked);
            cJSON_AddBoolToObject(o, "unlink_pending", st.unlink_pending);
            cJSON_AddBoolToObject(o, "not_saved", st.not_saved);
            cJSON_AddBoolToObject(o, "client_id_set", st.client_id_set);
            cJSON_AddStringToObject(o, "client_id", st.client_id);
            cJSON_AddBoolToObject(o, "auth_pending", st.auth_pending);
            cJSON_AddStringToObject(o, "last_error", st.last_error);
        }
        cJSON_AddItemToArray(arr, d);
    }
    return arr;
}

/* ---------------------------------------------------------------- running operations */

/* deadline_us (absolute esp_timer time, 0 = none) bounds the wait for the io lock and every request the operation starts. */
static esp_err_t run_op_until(const svc_service_t *s, const char *op, const cJSON *params, uint32_t wait_ms, int64_t deadline_us,
                              char *err, size_t err_len)
{
    if (err && err_len) {
        err[0] = 0;
    }
    if (deadline_us) {
        int64_t left_ms = (deadline_us - esp_timer_get_time()) / 1000;
        wait_ms = left_ms <= 0 ? 0 : (left_ms < (int64_t)wait_ms ? (uint32_t)left_ms : wait_ms);
    }
    esp_err_t e = svc_io_lock(s, wait_ms);
    if (e == ESP_OK) {
        rt_t *r = rt_of(s);
        ST_LOCK(r);
        r->op_deadline_us = deadline_us;
        ST_UNLOCK(r);
        e = (deadline_us && esp_timer_get_time() >= deadline_us) ? ESP_ERR_TIMEOUT : (esp_err_t)s->exec(s, op, params);
        if (e != ESP_OK && err && err_len) {
            svc_op_error(s, err, err_len);   /* this operation's own reason (reset when the lock was taken) */
        }
        ST_LOCK(r);
        r->op_deadline_us = 0;
        ST_UNLOCK(r);
        svc_io_unlock(s);
    } else if (err && err_len) {
        strlcpy(err, "別のリクエストを処理中です (しばらくして再試行してください)", err_len);
    }
    return e;
}

esp_err_t svc_run_op(const svc_service_t *s, const char *op, const cJSON *params, uint32_t wait_ms, char *err, size_t err_len)
{
    return run_op_until(s, op, params, wait_ms, 0, err, err_len);
}

esp_err_t services_call(const char *service, const char *op, const cJSON *params, char *err, size_t err_len)
{
    return services_call_until(service, op, params, 0, err, err_len);
}

esp_err_t services_call_until(const char *service, const char *op, const cJSON *params, int64_t deadline_us, char *err, size_t err_len)
{
    if (err && err_len) {
        err[0] = 0;
    }
    cJSON *a = params && cJSON_IsObject(params) ? cJSON_Duplicate(params, true) : cJSON_CreateObject();
    if (!a) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_DeleteItemFromObject(a, "type");
    cJSON_DeleteItemFromObject(a, "service");
    cJSON_DeleteItemFromObject(a, "op");
    cJSON_AddStringToObject(a, "type", "service");
    cJSON_AddStringToObject(a, "service", service ? service : "");
    cJSON_AddStringToObject(a, "op", op ? op : "");
    char verr[160] = "";
    esp_err_t e = ESP_ERR_INVALID_ARG;
    if (!svc_validate_action(a, verr, sizeof(verr))) {
        if (err && err_len) {
            strlcpy(err, verr, err_len);
        }
        cJSON_Delete(a);
        return e;
    }
    const svc_service_t *s = svc_find(service);
    if (s->queued) {
        s->queued(s, op, true);
    }
    e = run_op_until(s, op, a, 10000, deadline_us, err, err_len);
    if (s->queued) {
        s->queued(s, op, false);
    }
    cJSON_Delete(a);
    return e;
}

/* ---------------------------------------------------------------- action types */

static esp_err_t act_validate(const cJSON *a, char *err, size_t n)
{
    return svc_validate_action(a, err, n) ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static esp_err_t act_execute(const cJSON *a)
{
    const svc_service_t *s = svc_find(svc_param_str(a, "service"));
    const char *op = svc_param_str(a, "op");
    if (!s || !op) {
        return ESP_ERR_INVALID_ARG;
    }
    rt_t *r = rt_of(s);
    if (!strcmp(op, "_link") && r) {   /* internal (services_auth_finish) */
        const char *in = svc_param_str(a, "input");
        if (!in) {
            return ESP_ERR_INVALID_ARG;
        }
        const cJSON *dl = cJSON_GetObjectItem(a, "deadline_us"), *fid = cJSON_GetObjectItem(a, "fin_id");
        int64_t dl_us = cJSON_IsNumber(dl) ? (int64_t)dl->valuedouble : 0;
        uint32_t lock_ms = IO_WAIT_ACTION_MS;
        if (dl_us) {   /* the waiter's deadline also bounds the wait for the io lock (a job queued behind others may already be late) */
            int64_t left_ms = (dl_us - esp_timer_get_time()) / 1000;
            if (left_ms <= 0) {
                return ESP_ERR_TIMEOUT;
            }
            lock_ms = left_ms < (int64_t)lock_ms ? (uint32_t)left_ms : lock_ms;
        }
        uint32_t job_fin = cJSON_IsNumber(fid) ? (uint32_t)fid->valuedouble : 0;
        if (!fin_still_waiting(r, job_fin)) {   /* superseded / abandoned while queued: never start the exchange */
            return ESP_ERR_INVALID_STATE;
        }
        esp_err_t e = svc_io_lock(s, lock_ms);
        if (e != ESP_OK) {
            return e;
        }
        if (!fin_still_waiting(r, job_fin)) {   /* re-check: the lock wait may have outlived the attempt */
            svc_io_unlock(s);
            return ESP_ERR_INVALID_STATE;
        }
        const cJSON *jg = cJSON_GetObjectItem(a, "gen"), *ja = cJSON_GetObjectItem(a, "attempt");
        e = do_link(s, r, in, dl_us, job_fin,
                    cJSON_IsNumber(jg) ? (uint32_t)jg->valuedouble : 0, cJSON_IsNumber(ja) ? (uint32_t)ja->valuedouble : 0);
        svc_io_unlock(s);
        return e;
    }
    char err[96];
    if (!svc_validate_action(a, err, sizeof(err))) {   /* queued actions were validated at save time; the schema may have changed */
        ESP_LOGW(TAG, "%s", err);
        return ESP_ERR_INVALID_ARG;
    }
    return svc_run_op(s, op, a, IO_WAIT_ACTION_MS, NULL, 0);
}

static esp_err_t dial_validate(const cJSON *a, char *err, size_t n)
{
    return svc_validate_dial(a, err, n) ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static esp_err_t dial_execute(const cJSON *a)
{
    (void)a;
    return ESP_ERR_NOT_SUPPORTED;   /* a "dial" only belongs under a knob; it is not an action */
}

/* REQ-0060: not when it is run: the operations before it may wait for their answers for a while. */
static void act_queued(const cJSON *a, bool on)
{
    const cJSON *id = cJSON_GetObjectItem(a, "service"), *op = cJSON_GetObjectItem(a, "op");
    const svc_service_t *s = cJSON_IsString(id) ? svc_find(id->valuestring) : NULL;
    if (s && s->queued && cJSON_IsString(op)) {
        s->queued(s, op->valuestring, on);
    }
}

static const action_type_t ACTION_TYPE_SERVICE = { .type = "service", .validate = act_validate, .execute = act_execute, .queued = act_queued };
static const action_type_t ACTION_TYPE_SERVICE_DIAL = { .type = "service_dial", .validate = dial_validate, .execute = dial_execute };

bool services_available(void)
{
    return s_inited;
}

esp_err_t services_register(const svc_service_t *s)
{
    char err[128];
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    int i = svc_registry_add(s, err, sizeof(err));
    if (i < 0) {
        ESP_LOGE(TAG, "register: %s", err);
        return ESP_ERR_INVALID_ARG;
    }
    rt_t *r = &s_rt[i];
    memset(r, 0, sizeof(*r));
    r->svc = s;
    r->io = xSemaphoreCreateMutexStatic(&r->io_buf);   /* static: no allocation, so the registration (which the config validation
                                                          needs) cannot fail at runtime */
    r->st = xSemaphoreCreateMutexStatic(&r->st_buf);
    r->fin_mx = xSemaphoreCreateMutexStatic(&r->fin_buf);
    snprintf(r->ns, sizeof(r->ns), "svc_%s", s->id);
    nvs_load(r, NVS_KEY_CLIENT, r->client_id, sizeof(r->client_id));
    if (r->client_id[0] && !svc_client_id_valid(r->client_id)) {
        r->client_id[0] = 0;
    }
    char rec[SVC_CLIENT_ID_MAX + 2 + REFRESH_MAX + 1];
    nvs_load(r, NVS_KEY_REFRESH, rec, sizeof(rec));
    if (!svc_refresh_unpack(rec, r->client_id, r->refresh, sizeof(r->refresh)) && rec[0]) {
        ESP_LOGW(TAG, "%s: stored refresh token does not belong to the client id: ignored", s->id);
    }
    memset(rec, 0, sizeof(rec));
    ESP_LOGI(TAG, "%s: client_id %s, %s", s->id, r->client_id[0] ? "set" : "not set", r->refresh[0] ? "linked" : "not linked");
    return ESP_OK;
}

/* ---------------------------------------------------------------- key faces / generated pages */

/* The service and op of a {"type":"service",..} action, else NULL. */
static const svc_service_t *action_service(const cJSON *action, const char **op)
{
    const cJSON *type = cJSON_GetObjectItem(action, "type");
    const cJSON *sv = cJSON_GetObjectItem(action, "service");
    const cJSON *o = cJSON_GetObjectItem(action, "op");
    if (!cJSON_IsString(type) || strcmp(type->valuestring, "service") != 0 || !cJSON_IsString(sv) || !cJSON_IsString(o)) {
        return NULL;
    }
    *op = o->valuestring;
    return svc_find(sv->valuestring);
}

bool services_key_face(const cJSON *action, unsigned own, uint16_t *img, svc_face_t *out)
{
    memset(out, 0, sizeof(*out));
    const char *op = NULL;
    const svc_service_t *s = action_service(action, &op);
    return s && s->key_face && s->key_face(s, op, action, own, img, out);
}

/* REQ-0042 */
int services_key_state(const cJSON *action, char *text, size_t cap)
{
    text[0] = 0;
    const char *op = NULL;
    const svc_service_t *s = action_service(action, &op);
    return s && s->key_state ? s->key_state(s, op, text, cap) : -1;
}

static const svc_vpage_t *vpage_active(void)
{
    for (int i = 0; i < svc_count(); i++) {
        const svc_service_t *s = svc_at(i);
        if (s && s->vpage && s->vpage->active && s->vpage->active()) {
            return s->vpage;
        }
    }
    return NULL;
}

bool services_vpage_active(void)
{
    return vpage_active() != NULL;
}

bool services_vpage_key(int idx, uint16_t *img, svc_face_t *out)
{
    memset(out, 0, sizeof(*out));
    const svc_vpage_t *v = vpage_active();
    return v && v->key && v->key(idx, img, out);
}

bool services_vpage_touch(int idx)
{
    const svc_vpage_t *v = vpage_active();
    return v && v->touch && v->touch(idx);
}

bool services_vpage_rotate(int delta)
{
    const svc_vpage_t *v = vpage_active();
    return v && v->rotate && v->rotate(delta);
}

void services_vpage_close(void)
{
    const svc_vpage_t *v = vpage_active();
    if (v && v->close) {
        v->close();
    }
}

esp_err_t services_init(void)
{
    if (s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    s_inited = true;
    svc_img_init();
    esp_err_t e = actions_register(&ACTION_TYPE_SERVICE);
    if (e == ESP_OK) {
        e = actions_register(&ACTION_TYPE_SERVICE_DIAL);
    }
    return e;
}

esp_err_t services_start(void)
{
    /* Tasks that read the config (the dial task rebinds from it at its first wake, the image worker asks for redraws) start only
     * once config_init() has created the config lock. The dial task is optional: without it dials do nothing (svc_dial_* check
     * the task handle); the action types and schemas stay registered either way. */
    svc_img_start();
    esp_err_t te = svc_task_start();
    if (te != ESP_OK) {
        ESP_LOGE(TAG, "dial task: %s (continuing without dial modes)", esp_err_to_name(te));
    }
    return te;
}
