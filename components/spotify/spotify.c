/*
 * Spotify Web API client (ESP-IDF). Pure logic is in spotify_core.c (host tested); this file does NVS, PSA crypto,
 * esp_http_client and the action type. Never log tokens, codes or verifiers.
 *
 * Locks:  s_io  serialises every network operation (token refresh + player calls) and guards the volume cache. It can
 *               be held for several seconds. Taken (with a timeout) by the actions worker and the script task only.
 *         s_st  guards the small shared state (client_id, refresh/access token, pending authorization, last error,
 *               generation counter). Held for microseconds, never across network I/O, so the httpd task can read
 *               the status at any time.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "actions.h"
#include "spotify.h"

static const char *TAG = "spotify";

#define NVS_NS            "spotify"
#define NVS_KEY_CLIENT    "client_id"
#define NVS_KEY_REFRESH   "refresh"
#define TOKEN_URL         "https://accounts.spotify.com/api/token"
#define PLAYER_URL        "https://api.spotify.com/v1/me/player"
#define HTTP_TIMEOUT_MS   5000    /* per socket operation (connect, TLS, send, recv) */
#define BODY_MAX          (48 * 1024)   /* GET /me/player carries album/market lists: a few KB, rarely more */
#define IO_WAIT_ACTION_MS 20000   /* how long a queued action waits for the previous request (worst case 3 x 5 s + TLS) */
#define IO_WAIT_SCRIPT_MS 10000
#define VOL_CACHE_US      (10 * 1000000LL)
#define PENDING_MAX_US    (30 * 60 * 1000000LL)
#define ACCESS_MARGIN_US  (60 * 1000000LL)
#define REFRESH_MAX       512
#define ACCESS_MAX        512
#define VERIFIER_MAX      132
#define ERR_MAX           256     /* Japanese text: 3 bytes per character */

static SemaphoreHandle_t s_io, s_st;

/* ---- shared state (s_st) ---- */
static char s_client_id[SPOTIFY_CLIENT_ID_MAX + 1];
static char s_refresh[REFRESH_MAX];
static char s_access[ACCESS_MAX];
static int64_t s_access_exp_us;
static uint32_t s_gen;                 /* bumped when the link is dropped: late token results are discarded */
static char s_last_err[ERR_MAX];
static char s_verifier[VERIFIER_MAX];
static char s_state[32];
static int64_t s_pending_us;           /* 0 = no authorization pending */

/* ---- network-side state (s_io) ---- */
static int s_vol = -1;
static int64_t s_vol_us;

/* s_st is NULL only when spotify_init() failed to allocate it: every entry point then degrades to an error, not a crash. */
#define ST_LOCK()   do { if (s_st) { xSemaphoreTake(s_st, portMAX_DELAY); } } while (0)
#define ST_UNLOCK() do { if (s_st) { xSemaphoreGive(s_st); } } while (0)

static void set_err(const char *msg)
{
    ST_LOCK();
    strlcpy(s_last_err, msg, sizeof(s_last_err));
    ST_UNLOCK();
    ESP_LOGW(TAG, "%s", msg);
}

static void clear_err(void)
{
    ST_LOCK();
    s_last_err[0] = 0;
    ST_UNLOCK();
}

void spotify_last_error(char *out, size_t len)
{
    if (!out || !len) {
        return;
    }
    ST_LOCK();
    strlcpy(out, s_last_err, len);
    ST_UNLOCK();
}

/* ---------------------------------------------------------------- NVS */

static esp_err_t nvs_put(const char *key, const char *val)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(NVS_NS, NVS_READWRITE, &h);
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

static void nvs_load(const char *key, char *out, size_t cap)
{
    out[0] = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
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

typedef struct {
    int status;
    char *body;      /* malloc'd, NUL terminated (may be empty) */
    size_t len;
    int retry_after; /* seconds, 0 if absent */
} sp_resp_t;

static void resp_free(sp_resp_t *r)
{
    free(r->body);
    r->body = NULL;
}

/* One HTTPS request (cert bundle verified). body/ctype may be NULL. Returns ESP_OK when a complete HTTP answer arrived
 * (any status); r->body is owned by the caller. */
static esp_err_t sp_http(esp_http_client_method_t m, const char *url, const char *bearer, const char *ctype,
                         const char *body, sp_resp_t *r)
{
    memset(r, 0, sizeof(*r));
    esp_http_client_config_t cfg = {
        .url = url,
        .method = m,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .buffer_size = 2048,
        .buffer_size_tx = 1536,   /* URL + "Authorization: Bearer <~300 chars>" must fit */
        .crt_bundle_attach = esp_crt_bundle_attach,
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
        char *ra = NULL;
        if (esp_http_client_get_header(c, "Retry-After", &ra) == ESP_OK && ra) {
            r->retry_after = atoi(ra);
        }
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
        resp_free(r);
        return e;
    }
    r->body[n] = 0;
    r->len = n;
    return ESP_OK;
}

/* ---------------------------------------------------------------- tokens */

/* Store the tokens of a successful token endpoint answer (refresh may be empty = not rotated). */
static esp_err_t store_tokens(const char *access, const char *refresh, int expires_in, uint32_t gen)
{
    esp_err_t e = ESP_OK;
    ST_LOCK();
    if (gen != s_gen) {   /* unlinked / client_id changed while the request was in flight */
        ST_UNLOCK();
        return ESP_ERR_INVALID_STATE;
    }
    strlcpy(s_access, access, sizeof(s_access));
    s_access_exp_us = esp_timer_get_time() + (int64_t)expires_in * 1000000LL;
    if (refresh && refresh[0] && strcmp(refresh, s_refresh) != 0) {
        strlcpy(s_refresh, refresh, sizeof(s_refresh));
        e = nvs_put(NVS_KEY_REFRESH, refresh);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "storing the refresh token failed: %s", esp_err_to_name(e));
        }
    }
    ST_UNLOCK();
    return e;
}

/* Answer of the token endpoint to a user-facing error text. */
static void token_error(const sp_resp_t *r, bool linking)
{
    char reason[64];
    spotify_parse_api_error(r->body, reason, sizeof(reason));
    char msg[ERR_MAX];
    if (r->status == 400 && (!strncmp(reason, "Invalid refresh token", 21) || !strncmp(reason, "Refresh token revoked", 21))) {
        strlcpy(msg, "連携が失効しました。Web UI から再連携してください", sizeof(msg));
    } else if (r->status == 400 && linking) {
        snprintf(msg, sizeof(msg), "コードが無効か期限切れです。「認可を開始」からやり直してください (%.40s)", reason);
    } else if (r->status == 400 || r->status == 401) {
        snprintf(msg, sizeof(msg), "Client ID が正しくないか連携が無効です (HTTP %d %.40s)", r->status, reason);
    } else if (r->status == 429) {
        snprintf(msg, sizeof(msg), "Spotify のレート制限中です (Retry-After %d 秒)", r->retry_after);
    } else {
        snprintf(msg, sizeof(msg), "トークン取得に失敗 (HTTP %d %.40s)", r->status, reason);
    }
    set_err(msg);
}

/* Scratch buffers of the token calls live on the heap: the actions worker stack also has to hold the TLS handshake. */
typedef struct {
    char form[SPOTIFY_INPUT_MAX * 3 + 640];   /* code (<= 1024 chars, worst case %XX each) + verifier + client_id + fixed keys */
    char code[SPOTIFY_INPUT_MAX + 1];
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

/* Copy a valid access token into bearer, refreshing it first when needed (or when force). s_io must be held. */
static esp_err_t token_get(char *bearer, size_t cap, bool force)
{
    char cid[SPOTIFY_CLIENT_ID_MAX + 1];
    ST_LOCK();
    if (!force && s_access[0] && esp_timer_get_time() + ACCESS_MARGIN_US < s_access_exp_us) {
        strlcpy(bearer, s_access, cap);
        ST_UNLOCK();
        return ESP_OK;
    }
    strlcpy(cid, s_client_id, sizeof(cid));
    bool have_refresh = s_refresh[0] != 0;
    uint32_t gen = s_gen;
    ST_UNLOCK();
    if (!cid[0]) {
        set_err("Client ID が未設定です。Web UI の「Spotify」タブで設定してください");
        return ESP_ERR_INVALID_STATE;
    }
    if (!have_refresh) {
        set_err("Spotify に未連携です。Web UI の「Spotify」タブから連携してください");
        return ESP_ERR_INVALID_STATE;
    }
    tokbuf_t *t = calloc(1, sizeof(*t));
    if (!t) {
        set_err("メモリ不足です");
        return ESP_ERR_NO_MEM;
    }
    ST_LOCK();
    strlcpy(t->refresh, s_refresh, sizeof(t->refresh));
    ST_UNLOCK();
    esp_err_t e = ESP_ERR_INVALID_SIZE;
    sp_resp_t r;
    if (spotify_build_token_form_refresh(cid, t->refresh, t->form, sizeof(t->form)) < 0) {
        set_err("内部エラー: フォームが大きすぎます");
        goto out;
    }
    e = sp_http(HTTP_METHOD_POST, TOKEN_URL, NULL, "application/x-www-form-urlencoded", t->form, &r);
    if (e != ESP_OK) {
        set_err("Spotify に接続できません (accounts.spotify.com: ネットワーク / TLS を確認)");
        goto out;
    }
    int expires = 3600;
    if (r.status != 200 || !spotify_parse_token(r.body, t->access, sizeof(t->access), t->refresh_new, sizeof(t->refresh_new), &expires)) {
        token_error(&r, false);
        e = r.status == 429 ? ESP_FAIL : ESP_ERR_INVALID_STATE;
        resp_free(&r);
        goto out;
    }
    resp_free(&r);
    e = store_tokens(t->access, t->refresh_new, expires, gen);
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

/* ---------------------------------------------------------------- player calls (s_io held) */

static esp_err_t status_to_err(const sp_resp_t *r)
{
    if (r->status >= 200 && r->status < 300) {
        clear_err();
        return ESP_OK;
    }
    char reason[64];
    spotify_parse_api_error(r->body, reason, sizeof(reason));
    char msg[ERR_MAX];
    esp_err_t e = ESP_FAIL;
    switch (r->status) {
    case 401:
        strlcpy(msg, "認証に失敗しました。Web UI から再連携してください", sizeof(msg));
        e = ESP_ERR_INVALID_STATE;
        break;
    case 403:
        snprintf(msg, sizeof(msg), "操作が許可されていません (Premium が必要 / デバイス非対応: %.40s)", reason);
        break;
    case 404:
        if (!strcmp(reason, "NO_ACTIVE_DEVICE") || !reason[0]) {
            strlcpy(msg, "再生中のデバイスがありません (Spotify アプリで一度再生してください: NO_ACTIVE_DEVICE)", sizeof(msg));
        } else {
            snprintf(msg, sizeof(msg), "見つかりません (HTTP 404 %.40s)", reason);
        }
        e = ESP_ERR_NOT_FOUND;
        break;
    case 429:
        snprintf(msg, sizeof(msg), "Spotify のレート制限中です (Retry-After %d 秒)", r->retry_after);
        break;
    default:
        snprintf(msg, sizeof(msg), "Spotify エラー (HTTP %d %.40s)", r->status, reason);
        break;
    }
    set_err(msg);
    return e;
}

/* method + "/me/player<suffix>" with token handling and one retry after a 401. On ESP_OK (HTTP 2xx) r holds the answer;
 * otherwise r is freed. */
static esp_err_t player_call(esp_http_client_method_t m, const char *suffix, sp_resp_t *r)
{
    char url[256];
    memset(r, 0, sizeof(*r));
    snprintf(url, sizeof(url), PLAYER_URL "%s", suffix);
    char bearer[ACCESS_MAX];
    esp_err_t e = token_get(bearer, sizeof(bearer), false);
    for (int attempt = 0; e == ESP_OK; attempt++) {
        e = sp_http(m, url, bearer, NULL, NULL, r);
        if (e != ESP_OK) {
            set_err(e == ESP_ERR_INVALID_SIZE ? "Spotify の応答が大きすぎます"
                                              : "Spotify に接続できません (api.spotify.com: ネットワーク / TLS を確認)");
            break;
        }
        if (r->status == 401 && attempt == 0) {   /* access token expired early / revoked: refresh once */
            resp_free(r);
            e = token_get(bearer, sizeof(bearer), true);
            continue;
        }
        e = status_to_err(r);
        if (e != ESP_OK) {
            resp_free(r);
        }
        break;
    }
    memset(bearer, 0, sizeof(bearer));
    return e;
}

static esp_err_t simple_call(esp_http_client_method_t m, const char *suffix)
{
    sp_resp_t r;
    esp_err_t e = player_call(m, suffix, &r);
    if (e == ESP_OK) {
        resp_free(&r);
    }
    return e;
}

/* Append "?key=value" / "&key=value". Values are digits, true/false, repeat names or a validated device_id: no encoding needed. */
static void add_q(char *path, size_t cap, const char *key, const char *val)
{
    size_t l = strlen(path);
    snprintf(path + l, cap - l, "%c%s=%s", strchr(path, '?') ? '&' : '?', key, val);
}

/* Fetch GET /me/player into np (active == false for 204). */
static esp_err_t fetch_state(spotify_np_t *np)
{
    sp_resp_t r;
    esp_err_t e = player_call(HTTP_METHOD_GET, "", &r);
    if (e != ESP_OK) {
        memset(np, 0, sizeof(*np));
        np->volume = -1;
        return e;
    }
    if (r.status == 200 && r.len > 0) {
        if (!spotify_parse_player(r.body, np)) {
            resp_free(&r);
            set_err("Spotify の応答を解釈できません");
            return ESP_ERR_INVALID_RESPONSE;
        }
    } else {
        memset(np, 0, sizeof(*np));
        np->volume = -1;
    }
    resp_free(&r);
    if (np->active && np->volume >= 0) {
        s_vol = np->volume;
        s_vol_us = esp_timer_get_time();
    }
    return ESP_OK;
}

static esp_err_t volume_put(int v, const char *device_id)
{
    char path[160] = "/volume";
    char num[8];
    snprintf(num, sizeof(num), "%d", v);
    add_q(path, sizeof(path), "volume_percent", num);
    if (device_id[0]) {
        add_q(path, sizeof(path), "device_id", device_id);
    }
    esp_err_t e = simple_call(HTTP_METHOD_PUT, path);
    if (e == ESP_OK) {
        s_vol = v;
        s_vol_us = esp_timer_get_time();
    } else {
        s_vol = -1;   /* unknown now: re-read next time */
    }
    return e;
}

static esp_err_t simple_dev(esp_http_client_method_t m, const char *base, const char *device_id)
{
    char path[160];
    strlcpy(path, base, sizeof(path));
    if (device_id[0]) {
        add_q(path, sizeof(path), "device_id", device_id);
    }
    return simple_call(m, path);
}

static esp_err_t run_cmd(const spotify_cmd_t *c)
{
    spotify_np_t np;
    esp_err_t e;
    switch (c->op) {
    case SPOTIFY_OP_PLAY:
        return simple_dev(HTTP_METHOD_PUT, "/play", c->device_id);
    case SPOTIFY_OP_PAUSE:
        return simple_dev(HTTP_METHOD_PUT, "/pause", c->device_id);
    case SPOTIFY_OP_NEXT:
        return simple_dev(HTTP_METHOD_POST, "/next", c->device_id);
    case SPOTIFY_OP_PREV:
        return simple_dev(HTTP_METHOD_POST, "/previous", c->device_id);
    case SPOTIFY_OP_PLAY_PAUSE:
        e = fetch_state(&np);
        if (e != ESP_OK) {
            return e;
        }
        /* nothing active: a plain "play" resumes the last device or answers NO_ACTIVE_DEVICE (404) */
        return (np.active && np.is_playing) ? simple_dev(HTTP_METHOD_PUT, "/pause", c->device_id)
                                            : simple_dev(HTTP_METHOD_PUT, "/play", c->device_id);
    case SPOTIFY_OP_VOLUME_SET:
        return volume_put(spotify_clamp_volume(c->value), c->device_id);
    case SPOTIFY_OP_VOLUME_UP:
    case SPOTIFY_OP_VOLUME_DOWN: {
        int cur = -1;
        /* Knob rotation sends many steps in a row: use our own last-known volume for a few seconds instead of reading it
         * back before every step (halves the requests). Tradeoff: a change made elsewhere within VOL_CACHE_US is overwritten. */
        if (s_vol >= 0 && esp_timer_get_time() - s_vol_us < VOL_CACHE_US) {
            cur = s_vol;
        } else {
            e = fetch_state(&np);
            if (e != ESP_OK) {
                return e;
            }
            if (!np.active) {
                set_err("再生中のデバイスがありません (Spotify アプリで一度再生してください: NO_ACTIVE_DEVICE)");
                return ESP_ERR_NOT_FOUND;
            }
            if (np.volume < 0) {
                set_err("このデバイスは音量を変更できません");
                return ESP_ERR_NOT_SUPPORTED;
            }
            cur = np.volume;
        }
        int next = spotify_volume_step(cur, c->op == SPOTIFY_OP_VOLUME_UP ? c->step : -c->step);
        if (next == cur) {
            s_vol_us = esp_timer_get_time();
            return ESP_OK;   /* already at 0 / 100 */
        }
        return volume_put(next, c->device_id);
    }
    case SPOTIFY_OP_SHUFFLE:
    case SPOTIFY_OP_REPEAT: {
        e = fetch_state(&np);
        if (e != ESP_OK) {
            return e;
        }
        if (!np.active) {
            set_err("再生中のデバイスがありません (Spotify アプリで一度再生してください: NO_ACTIVE_DEVICE)");
            return ESP_ERR_NOT_FOUND;
        }
        char path[160];
        if (c->op == SPOTIFY_OP_SHUFFLE) {
            strlcpy(path, "/shuffle", sizeof(path));
            add_q(path, sizeof(path), "state", np.shuffle ? "false" : "true");
        } else {
            strlcpy(path, "/repeat", sizeof(path));
            add_q(path, sizeof(path), "state", spotify_repeat_next(np.repeat));
        }
        if (c->device_id[0]) {
            add_q(path, sizeof(path), "device_id", c->device_id);
        }
        return simple_call(HTTP_METHOD_PUT, path);
    }
    default:
        return ESP_ERR_INVALID_ARG;
    }
}

static esp_err_t io_lock(uint32_t wait_ms)
{
    if (!s_io || xSemaphoreTake(s_io, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        set_err("Spotify への別のリクエストが処理中です (しばらくして再試行してください)");
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static esp_err_t exec_locked(const spotify_cmd_t *cmd, uint32_t wait_ms)
{
    esp_err_t e = io_lock(wait_ms);
    if (e != ESP_OK) {
        return e;
    }
    e = run_cmd(cmd);
    xSemaphoreGive(s_io);
    return e;
}

esp_err_t spotify_exec(const spotify_cmd_t *cmd)
{
    return cmd ? exec_locked(cmd, IO_WAIT_SCRIPT_MS) : ESP_ERR_INVALID_ARG;
}

esp_err_t spotify_now_playing(spotify_np_t *np)
{
    if (!np) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t e = io_lock(IO_WAIT_SCRIPT_MS);
    if (e != ESP_OK) {
        memset(np, 0, sizeof(*np));
        np->volume = -1;
        return e;
    }
    e = fetch_state(np);
    xSemaphoreGive(s_io);
    return e;
}

/* ---------------------------------------------------------------- linking */

/* Runs on the actions worker (op "_link"), s_io held. */
static esp_err_t do_link(const char *input)
{
    char cid[SPOTIFY_CLIENT_ID_MAX + 1], verifier[VERIFIER_MAX], state[32];
    ST_LOCK();
    bool pending = s_pending_us && esp_timer_get_time() - s_pending_us < PENDING_MAX_US;
    strlcpy(cid, s_client_id, sizeof(cid));
    strlcpy(verifier, s_verifier, sizeof(verifier));
    strlcpy(state, s_state, sizeof(state));
    uint32_t gen = s_gen;
    ST_UNLOCK();
    esp_err_t e = ESP_ERR_INVALID_STATE;
    tokbuf_t *t = NULL;
    if (!cid[0]) {
        set_err("Client ID が未設定です");
        goto out;
    }
    if (!pending) {
        set_err("認可が開始されていないか期限切れです。先に「認可を開始」を押してください");
        goto out;
    }
    t = calloc(1, sizeof(*t));
    if (!t) {
        set_err("メモリ不足です");
        e = ESP_ERR_NO_MEM;
        goto out;
    }
    char perr[ERR_MAX];
    if (!spotify_parse_redirect_input(input, state, t->code, sizeof(t->code), perr, sizeof(perr))) {
        set_err(perr);
        e = ESP_ERR_INVALID_ARG;
        goto out;
    }
    if (spotify_build_token_form_code(cid, t->code, verifier, t->form, sizeof(t->form)) < 0) {
        set_err("内部エラー: フォームが大きすぎます");
        e = ESP_ERR_INVALID_SIZE;
        goto out;
    }
    sp_resp_t r;
    e = sp_http(HTTP_METHOD_POST, TOKEN_URL, NULL, "application/x-www-form-urlencoded", t->form, &r);
    if (e != ESP_OK) {
        set_err("Spotify に接続できません (accounts.spotify.com: ネットワーク / TLS を確認)");
        goto out;
    }
    int expires = 3600;
    if (r.status != 200 || !spotify_parse_token(r.body, t->access, sizeof(t->access), t->refresh_new, sizeof(t->refresh_new), &expires)) {
        token_error(&r, true);
        resp_free(&r);
        e = ESP_FAIL;
        goto out;
    }
    resp_free(&r);
    if (!t->refresh_new[0]) {
        set_err("Spotify が refresh token を返しませんでした");
        e = ESP_FAIL;
        goto out;
    }
    ST_LOCK();
    bool same = gen == s_gen;
    if (same) {
        s_pending_us = 0;
        memset(s_verifier, 0, sizeof(s_verifier));
        memset(s_state, 0, sizeof(s_state));
        s_refresh[0] = 0;   /* store_tokens() sees a change and persists it */
    }
    ST_UNLOCK();
    if (!same) {
        set_err("連携中に設定が変更されました。やり直してください");
        e = ESP_ERR_INVALID_STATE;
        goto out;
    }
    e = store_tokens(t->access, t->refresh_new, expires, gen);
    if (e != ESP_OK) {
        set_err("トークンを NVS に保存できませんでした");
        goto out;
    }
    s_vol = -1;
    clear_err();
    ESP_LOGI(TAG, "linked");
out:
    memset(verifier, 0, sizeof(verifier));
    tokbuf_free(t);
    return e;
}

esp_err_t spotify_link_finish(const char *input, uint32_t wait_ms, char *err, size_t err_len)
{
    if (err && err_len) {
        err[0] = 0;
    }
    if (!input || !input[0] || strlen(input) > SPOTIFY_INPUT_MAX + 64) {
        if (err && err_len) {
            strlcpy(err, "URL またはコードを貼り付けてください", err_len);
        }
        return ESP_ERR_INVALID_ARG;
    }
    clear_err();
    cJSON *a = cJSON_CreateObject();
    if (!a) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(a, "type", "spotify");
    cJSON_AddStringToObject(a, "op", "_link");
    cJSON_AddStringToObject(a, "input", input);
    esp_err_t e = actions_execute_bounded(a, wait_ms);   /* not validate()d: "_link" is internal */
    cJSON_Delete(a);
    if (e != ESP_OK && err && err_len) {
        spotify_last_error(err, err_len);
        if (!err[0]) {
            strlcpy(err, e == ESP_ERR_TIMEOUT ? "Spotify との通信が時間内に終わりませんでした" : "連携に失敗しました", err_len);
        }
    }
    return e;
}

esp_err_t spotify_auth_start(char *url, size_t url_len, char *err, size_t err_len)
{
    char cid[SPOTIFY_CLIENT_ID_MAX + 1];
    ST_LOCK();
    strlcpy(cid, s_client_id, sizeof(cid));
    ST_UNLOCK();
    if (!cid[0]) {
        if (err && err_len) {
            strlcpy(err, "先に Client ID を設定してください", err_len);
        }
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t rnd[64], digest[32], srnd[16];
    char verifier[VERIFIER_MAX], challenge[48], state[32];
    bool ok = rand_bytes(rnd, sizeof(rnd)) && rand_bytes(srnd, sizeof(srnd)) &&
              spotify_b64url(rnd, sizeof(rnd), verifier, sizeof(verifier)) > 0 && spotify_verifier_valid(verifier) &&
              sha256((const uint8_t *)verifier, strlen(verifier), digest) &&
              spotify_b64url(digest, sizeof(digest), challenge, sizeof(challenge)) > 0 &&
              spotify_b64url(srnd, sizeof(srnd), state, sizeof(state)) > 0;
    memset(rnd, 0, sizeof(rnd));
    if (!ok || spotify_build_authorize_url(cid, challenge, state, url, url_len) < 0) {
        memset(verifier, 0, sizeof(verifier));
        if (err && err_len) {
            strlcpy(err, "認可 URL を作成できませんでした", err_len);
        }
        return ESP_FAIL;
    }
    ST_LOCK();
    strlcpy(s_verifier, verifier, sizeof(s_verifier));
    strlcpy(s_state, state, sizeof(s_state));
    s_pending_us = esp_timer_get_time();
    ST_UNLOCK();
    memset(verifier, 0, sizeof(verifier));
    return ESP_OK;
}

/* Drop tokens + pending authorization (s_st NOT held). */
static void forget_link(void)
{
    ST_LOCK();
    s_gen++;
    s_refresh[0] = 0;
    memset(s_access, 0, sizeof(s_access));
    s_access_exp_us = 0;
    s_pending_us = 0;
    memset(s_verifier, 0, sizeof(s_verifier));
    memset(s_state, 0, sizeof(s_state));
    s_last_err[0] = 0;
    ST_UNLOCK();
}

esp_err_t spotify_unlink(void)
{
    forget_link();
    return nvs_put(NVS_KEY_REFRESH, NULL);
}

esp_err_t spotify_set_client_id(const char *id, char *err, size_t err_len)
{
    if (!id || (id[0] && !spotify_client_id_valid(id))) {
        if (err && err_len) {
            strlcpy(err, "Client ID は英数字 8〜64 文字です", err_len);
        }
        return ESP_ERR_INVALID_ARG;
    }
    ST_LOCK();
    bool changed = strcmp(id, s_client_id) != 0;
    ST_UNLOCK();
    if (!changed) {
        return ESP_OK;
    }
    forget_link();   /* the refresh token is bound to the app that issued it */
    esp_err_t e = nvs_put(NVS_KEY_REFRESH, NULL);
    if (e == ESP_OK) {
        e = nvs_put(NVS_KEY_CLIENT, id);
    }
    if (e != ESP_OK) {
        if (err && err_len) {
            strlcpy(err, "NVS への保存に失敗しました", err_len);
        }
        return e;
    }
    ST_LOCK();
    strlcpy(s_client_id, id, sizeof(s_client_id));
    ST_UNLOCK();
    return ESP_OK;
}

void spotify_status(spotify_status_t *out)
{
    memset(out, 0, sizeof(*out));
    ST_LOCK();
    out->linked = s_refresh[0] != 0;
    out->client_id_set = s_client_id[0] != 0;
    strlcpy(out->client_id, s_client_id, sizeof(out->client_id));
    out->auth_pending = s_pending_us && esp_timer_get_time() - s_pending_us < PENDING_MAX_US;
    strlcpy(out->last_error, s_last_err, sizeof(out->last_error));
    ST_UNLOCK();
}

/* ---------------------------------------------------------------- action type */

static esp_err_t act_validate(const cJSON *a, char *err, size_t n)
{
    return spotify_cmd_from_json(a, NULL, err, n) ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static esp_err_t act_execute(const cJSON *a)
{
    const cJSON *op = cJSON_GetObjectItem(a, "op");
    if (cJSON_IsString(op) && !strcmp(op->valuestring, "_link")) {   /* internal (spotify_link_finish) */
        const cJSON *in = cJSON_GetObjectItem(a, "input");
        if (!cJSON_IsString(in)) {
            return ESP_ERR_INVALID_ARG;
        }
        esp_err_t e = io_lock(IO_WAIT_ACTION_MS);
        if (e != ESP_OK) {
            return e;
        }
        e = do_link(in->valuestring);
        xSemaphoreGive(s_io);
        return e;
    }
    spotify_cmd_t c;
    char err[96];
    if (!spotify_cmd_from_json(a, &c, err, sizeof(err))) {
        ESP_LOGW(TAG, "%s", err);
        return ESP_ERR_INVALID_ARG;
    }
    return exec_locked(&c, IO_WAIT_ACTION_MS);
}

static const action_type_t ACTION_TYPE_SPOTIFY = { .type = "spotify", .validate = act_validate, .execute = act_execute };

bool spotify_available(void)
{
    return s_io && s_st;
}

esp_err_t spotify_init(void)
{
    if (s_io) {
        return ESP_ERR_INVALID_STATE;
    }
    s_io = xSemaphoreCreateMutex();
    s_st = xSemaphoreCreateMutex();
    if (!s_io || !s_st) {
        return ESP_ERR_NO_MEM;
    }
    nvs_load(NVS_KEY_CLIENT, s_client_id, sizeof(s_client_id));
    nvs_load(NVS_KEY_REFRESH, s_refresh, sizeof(s_refresh));
    if (s_client_id[0] && !spotify_client_id_valid(s_client_id)) {
        s_client_id[0] = 0;
    }
    ESP_LOGI(TAG, "client_id %s, %s", s_client_id[0] ? "set" : "not set", s_refresh[0] ? "linked" : "not linked");
    return actions_register(&ACTION_TYPE_SPOTIFY);
}
