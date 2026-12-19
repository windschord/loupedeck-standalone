/*
 * Service registry runtime: registration, NVS state, OAuth2 PKCE linking, HTTPS with token handling and the "service" /
 * "service_dial" action types. Pure logic lives in svc_core.c (host tested). Never log tokens, codes or verifiers.
 *
 * Locks per service:  io  serialises every network operation (token refresh + API calls); can be held for up to ~15 s.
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
#include "psa/crypto.h"
#include "actions.h"
#include "services_internal.h"

static const char *TAG = "services";

#define HTTP_TIMEOUT_MS   5000    /* per socket operation (connect, TLS, send, recv) */
#define BODY_MAX          (48 * 1024)
#define IO_WAIT_ACTION_MS 20000   /* a queued action waits for the previous request (worst case 3 x 5 s + TLS) */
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
    SemaphoreHandle_t io, st;
    char ns[16];                      /* NVS namespace "svc_<id>" (<= 15 chars: ids are <= 11 chars) */
    char client_id[SVC_CLIENT_ID_MAX + 1];
    char refresh[REFRESH_MAX];
    char access[ACCESS_MAX];
    int64_t access_exp_us;
    uint32_t gen;                     /* bumped when the link is dropped: late token results are discarded */
    char last_err[ERR_MAX];
    char verifier[VERIFIER_MAX];
    char state[32];
    int64_t pending_us;               /* 0 = no authorization pending */
} rt_t;

static rt_t s_rt[SVC_MAX_SERVICES];
static bool s_inited;

static rt_t *rt_of(const svc_service_t *s)
{
    int i = svc_index(s);
    return i >= 0 ? &s_rt[i] : NULL;
}

#define ST_LOCK(r)   xSemaphoreTake((r)->st, portMAX_DELAY)
#define ST_UNLOCK(r) xSemaphoreGive((r)->st)

/* ---------------------------------------------------------------- errors / locks */

void svc_set_error(const svc_service_t *s, const char *msg)
{
    rt_t *r = rt_of(s);
    if (r) {
        ST_LOCK(r);
        strlcpy(r->last_err, msg, sizeof(r->last_err));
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
        strlcpy(out, r->last_err, len);
        ST_UNLOCK(r);
    }
}

esp_err_t svc_io_lock(const svc_service_t *s, uint32_t wait_ms)
{
    rt_t *r = rt_of(s);
    if (!r || xSemaphoreTake(r->io, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        svc_set_error(s, "別のリクエストを処理中です (しばらくして再試行してください)");
        return ESP_ERR_TIMEOUT;
    }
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

/* esp_http_client_get_header() only reads the REQUEST headers: the response's Retry-After has to be captured here. */
static esp_err_t resp_event(esp_http_client_event_t *ev)
{
    if (ev->event_id == HTTP_EVENT_ON_HEADER && ev->user_data && ev->header_key && ev->header_value &&
        strcasecmp(ev->header_key, "Retry-After") == 0) {
        long v = strtol(ev->header_value, NULL, 10);   /* seconds; an HTTP-date form yields 0 */
        ((svc_resp_t *)ev->user_data)->retry_after = v < 0 ? 0 : (v > 86400 ? 86400 : (int)v);
    }
    return ESP_OK;
}

esp_err_t svc_http(svc_http_method_t m, const char *url, const char *bearer, const char *ctype, const char *body, svc_resp_t *r)
{
    static const esp_http_client_method_t METHODS[] = { HTTP_METHOD_GET, HTTP_METHOD_POST, HTTP_METHOD_PUT };
    memset(r, 0, sizeof(*r));
    esp_http_client_config_t cfg = {
        .url = url,
        .method = METHODS[m],
        .timeout_ms = HTTP_TIMEOUT_MS,
        .buffer_size = 2048,
        .buffer_size_tx = 1536,   /* URL + "Authorization: Bearer <~300 chars>" must fit */
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = resp_event,
        .user_data = r,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t e = ESP_OK;
    if (bearer) {
        char auth[ACCESS_MAX + 16];
        snprintf(auth, sizeof(auth), "Bearer %s", bearer);
        e = esp_http_client_set_header(c, "Authorization", auth);
        memset(auth, 0, sizeof(auth));
    }
    if (e == ESP_OK && ctype) {
        e = esp_http_client_set_header(c, "Content-Type", ctype);
    }
    int blen = body ? (int)strlen(body) : 0;
    if (e == ESP_OK) {
        e = esp_http_client_open(c, blen);   /* blen == 0 sends "Content-Length: 0" for PUT/POST, which Spotify requires */
    }
    if (e == ESP_OK && blen && esp_http_client_write(c, body, blen) != blen) {
        e = ESP_FAIL;
    }
    if (e == ESP_OK && esp_http_client_fetch_headers(c) < 0) {
        e = ESP_FAIL;
    }
    if (e == ESP_OK) {
        r->status = esp_http_client_get_status_code(c);
        r->body = malloc(BODY_MAX + 1);
        if (!r->body) {
            e = ESP_ERR_NO_MEM;
        }
    }
    size_t n = 0;
    while (e == ESP_OK && n < BODY_MAX) {
        int got = esp_http_client_read(c, r->body + n, (int)(BODY_MAX - n));
        if (got < 0) {
            e = ESP_FAIL;
        } else if (got == 0) {
            break;
        } else {
            n += (size_t)got;
        }
    }
    if (e == ESP_OK && n == BODY_MAX) {
        char extra;
        if (esp_http_client_read(c, &extra, 1) > 0) {
            e = ESP_ERR_INVALID_SIZE;   /* longer than we are willing to buffer */
        }
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    if (e != ESP_OK) {
        svc_resp_free(r);
        return e;
    }
    r->body[n] = 0;
    r->len = n;
    return ESP_OK;
}

/* ---------------------------------------------------------------- tokens */

/* Store the tokens of a successful token endpoint answer (refresh may be empty = not rotated). */
static esp_err_t store_tokens(rt_t *r, const char *access, const char *refresh, int expires_in, uint32_t gen)
{
    esp_err_t e = ESP_OK;
    ST_LOCK(r);
    if (gen != r->gen) {   /* unlinked / client_id changed while the request was in flight */
        ST_UNLOCK(r);
        return ESP_ERR_INVALID_STATE;
    }
    strlcpy(r->access, access, sizeof(r->access));
    r->access_exp_us = esp_timer_get_time() + (int64_t)expires_in * 1000000LL;
    if (refresh && refresh[0] && strcmp(refresh, r->refresh) != 0) {   /* refresh-token rotation: persist the new one */
        strlcpy(r->refresh, refresh, sizeof(r->refresh));
        e = nvs_put(r, NVS_KEY_REFRESH, refresh);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "storing the refresh token failed: %s", esp_err_to_name(e));
        }
    }
    ST_UNLOCK(r);
    return e;
}

/* Answer of the token endpoint to a user-facing error text. */
static void token_error(const svc_service_t *s, const svc_resp_t *resp, bool linking)
{
    char reason[64];
    svc_parse_api_error(resp->body, reason, sizeof(reason));
    char msg[ERR_MAX];
    if (resp->status == 400 && (!strncmp(reason, "Invalid refresh token", 21) || !strncmp(reason, "Refresh token revoked", 21))) {
        snprintf(msg, sizeof(msg), "%s の連携が失効しました。「連携」タブから再連携してください", s->name);
    } else if (resp->status == 400 && linking) {
        snprintf(msg, sizeof(msg), "コードが無効か期限切れです。「認可を開始」からやり直してください (%.40s)", reason);
    } else if (resp->status == 400 || resp->status == 401) {
        snprintf(msg, sizeof(msg), "Client ID が正しくないか連携が無効です (HTTP %d %.40s)", resp->status, reason);
    } else if (resp->status == 429) {
        snprintf(msg, sizeof(msg), "%s のレート制限中です (Retry-After %d 秒)", s->name, resp->retry_after);
    } else {
        snprintf(msg, sizeof(msg), "トークン取得に失敗 (HTTP %d %.40s)", resp->status, reason);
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
static esp_err_t token_get(const svc_service_t *s, rt_t *r, char *bearer, size_t cap, bool force)
{
    char cid[SVC_CLIENT_ID_MAX + 1];
    ST_LOCK(r);
    if (!force && r->access[0] && esp_timer_get_time() + ACCESS_MARGIN_US < r->access_exp_us) {
        strlcpy(bearer, r->access, cap);
        ST_UNLOCK(r);
        return ESP_OK;
    }
    strlcpy(cid, r->client_id, sizeof(cid));
    bool have_refresh = r->refresh[0] != 0;
    uint32_t gen = r->gen;
    ST_UNLOCK(r);
    char msg[ERR_MAX];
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
    e = svc_http(SVC_HTTP_POST, s->oauth->token_url, NULL, "application/x-www-form-urlencoded", t->form, &resp);
    if (e != ESP_OK) {
        svc_set_error(s, "認証サーバーに接続できません (ネットワーク / TLS を確認)");
        goto out;
    }
    int expires = 3600;
    if (resp.status != 200 || !svc_parse_token(resp.body, t->access, sizeof(t->access), t->refresh_new, sizeof(t->refresh_new), &expires)) {
        token_error(s, &resp, false);
        e = resp.status == 429 ? ESP_FAIL : ESP_ERR_INVALID_STATE;
        svc_resp_free(&resp);
        goto out;
    }
    svc_resp_free(&resp);
    e = store_tokens(r, t->access, t->refresh_new, expires, gen);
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
    esp_err_t e = token_get(s, r, bearer, sizeof(bearer), false);
    for (int attempt = 0; e == ESP_OK; attempt++) {
        e = svc_http(m, url, bearer, ctype, body, resp);
        if (e != ESP_OK) {
            svc_set_error(s, e == ESP_ERR_INVALID_SIZE ? "応答が大きすぎます"
                                                       : "サーバーに接続できません (ネットワーク / TLS を確認)");
            break;
        }
        if (resp->status == 401 && attempt == 0) {   /* access token expired early / revoked: refresh once */
            svc_resp_free(resp);
            e = token_get(s, r, bearer, sizeof(bearer), true);
            continue;
        }
        break;
    }
    memset(bearer, 0, sizeof(bearer));
    return e;
}

/* ---------------------------------------------------------------- linking */

/* Runs on the actions worker (op "_link"), io lock held. */
static esp_err_t do_link(const svc_service_t *s, rt_t *r, const char *input)
{
    char cid[SVC_CLIENT_ID_MAX + 1], verifier[VERIFIER_MAX], state[32];
    ST_LOCK(r);
    bool pending = r->pending_us && esp_timer_get_time() - r->pending_us < PENDING_MAX_US;
    strlcpy(cid, r->client_id, sizeof(cid));
    strlcpy(verifier, r->verifier, sizeof(verifier));
    strlcpy(state, r->state, sizeof(state));
    uint32_t gen = r->gen;
    ST_UNLOCK(r);
    esp_err_t e = ESP_ERR_INVALID_STATE;
    tokbuf_t *t = NULL;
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
    e = svc_http(SVC_HTTP_POST, s->oauth->token_url, NULL, "application/x-www-form-urlencoded", t->form, &resp);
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
    ST_LOCK(r);
    bool same = gen == r->gen;
    if (same) {
        r->pending_us = 0;
        memset(r->verifier, 0, sizeof(r->verifier));
        memset(r->state, 0, sizeof(r->state));
        r->refresh[0] = 0;   /* store_tokens() sees a change and persists it */
    }
    ST_UNLOCK(r);
    if (!same) {
        svc_set_error(s, "連携中に設定が変更されました。やり直してください");
        e = ESP_ERR_INVALID_STATE;
        goto out;
    }
    e = store_tokens(r, t->access, t->refresh_new, expires, gen);
    if (e != ESP_OK) {
        svc_set_error(s, "トークンを NVS に保存できませんでした");
        goto out;
    }
    svc_clear_error(s);
    ESP_LOGI(TAG, "%s: linked", s->id);
out:
    memset(verifier, 0, sizeof(verifier));
    tokbuf_free(t);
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
    svc_clear_error(s);
    cJSON *a = cJSON_CreateObject();
    if (!a) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(a, "type", "service");
    cJSON_AddStringToObject(a, "service", s->id);
    cJSON_AddStringToObject(a, "op", "_link");
    cJSON_AddStringToObject(a, "input", input);
    esp_err_t e = actions_execute_bounded(a, wait_ms);   /* not validate()d: "_link" is internal */
    cJSON_Delete(a);
    if (e != ESP_OK && err && err_len) {
        svc_last_error(s, err, err_len);
        if (!err[0]) {
            strlcpy(err, e == ESP_ERR_TIMEOUT ? "通信が時間内に終わりませんでした" : "連携に失敗しました", err_len);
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
    ST_UNLOCK(r);
    memset(verifier, 0, sizeof(verifier));
    return ESP_OK;
}

/* Drop tokens + pending authorization (st NOT held). */
static void forget_link(rt_t *r)
{
    ST_LOCK(r);
    r->gen++;
    r->refresh[0] = 0;
    memset(r->access, 0, sizeof(r->access));
    r->access_exp_us = 0;
    r->pending_us = 0;
    memset(r->verifier, 0, sizeof(r->verifier));
    memset(r->state, 0, sizeof(r->state));
    r->last_err[0] = 0;
    ST_UNLOCK(r);
}

esp_err_t services_unlink(const svc_service_t *s)
{
    rt_t *r = rt_of(s);
    if (!r) {
        return ESP_ERR_INVALID_ARG;
    }
    forget_link(r);
    return nvs_put(r, NVS_KEY_REFRESH, NULL);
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
    forget_link(r);   /* the refresh token is bound to the app that issued it */
    esp_err_t e = nvs_put(r, NVS_KEY_REFRESH, NULL);
    if (e == ESP_OK) {
        e = nvs_put(r, NVS_KEY_CLIENT, id);
    }
    if (e != ESP_OK) {
        if (err && err_len) {
            strlcpy(err, "NVS への保存に失敗しました", err_len);
        }
        return e;
    }
    ST_LOCK(r);
    strlcpy(r->client_id, id, sizeof(r->client_id));
    ST_UNLOCK(r);
    return ESP_OK;
}

void services_status(const svc_service_t *s, svc_status_t *out)
{
    memset(out, 0, sizeof(*out));
    rt_t *r = rt_of(s);
    if (!r) {
        return;
    }
    ST_LOCK(r);
    out->linked = s->auth == SVC_AUTH_NONE || r->refresh[0] != 0;
    out->client_id_set = r->client_id[0] != 0;
    strlcpy(out->client_id, r->client_id, sizeof(out->client_id));
    out->auth_pending = r->pending_us && esp_timer_get_time() - r->pending_us < PENDING_MAX_US;
    strlcpy(out->last_error, r->last_err, sizeof(out->last_error));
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

esp_err_t svc_run_op(const svc_service_t *s, const char *op, const cJSON *params, uint32_t wait_ms)
{
    esp_err_t e = svc_io_lock(s, wait_ms);
    if (e != ESP_OK) {
        return e;
    }
    e = (esp_err_t)s->exec(s, op, params);
    svc_io_unlock(s);
    return e;
}

esp_err_t services_call(const char *service, const char *op, const cJSON *params, char *err, size_t err_len)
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
    e = svc_run_op(s, op, a, 10000);
    cJSON_Delete(a);
    if (e != ESP_OK && err && err_len) {
        svc_last_error(s, err, err_len);
    }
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
        esp_err_t e = svc_io_lock(s, IO_WAIT_ACTION_MS);
        if (e != ESP_OK) {
            return e;
        }
        e = do_link(s, r, in);
        svc_io_unlock(s);
        return e;
    }
    char err[96];
    if (!svc_validate_action(a, err, sizeof(err))) {   /* queued actions were validated at save time; the schema may have changed */
        ESP_LOGW(TAG, "%s", err);
        return ESP_ERR_INVALID_ARG;
    }
    return svc_run_op(s, op, a, IO_WAIT_ACTION_MS);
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

static const action_type_t ACTION_TYPE_SERVICE = { .type = "service", .validate = act_validate, .execute = act_execute };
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
    r->io = xSemaphoreCreateMutex();
    r->st = xSemaphoreCreateMutex();
    if (!r->io || !r->st) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(r->ns, sizeof(r->ns), "svc_%s", s->id);
    nvs_load(r, NVS_KEY_CLIENT, r->client_id, sizeof(r->client_id));
    nvs_load(r, NVS_KEY_REFRESH, r->refresh, sizeof(r->refresh));
    if (r->client_id[0] && !svc_client_id_valid(r->client_id)) {
        r->client_id[0] = 0;
    }
    ESP_LOGI(TAG, "%s: client_id %s, %s", s->id, r->client_id[0] ? "set" : "not set", r->refresh[0] ? "linked" : "not linked");
    return ESP_OK;
}

esp_err_t services_init(void)
{
    if (s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    s_inited = true;
    esp_err_t e = actions_register(&ACTION_TYPE_SERVICE);
    if (e == ESP_OK) {
        e = actions_register(&ACTION_TYPE_SERVICE_DIAL);
    }
    if (e == ESP_OK) {
        e = svc_task_start();
    }
    return e;
}
