/*
 * Spotify service (ESP-IDF side). Pure logic (tables, URI normalisation, JSON parsing) is in spotify_core.c (host tested);
 * token handling, HTTPS and locking come from the services component. Never log tokens.
 *
 * exec() / dial hooks are called with the service's io lock held (one request at a time). The caches below are also read by
 * dial_view() / dial_count() without that lock (the service task draws the side screen while a request may be running), so
 * they have their own small mutex that is never held across network I/O.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "config.h"
#include "services.h"
#include "spotify.h"
#include "spotify_view_core.h"

#define API "https://api.spotify.com/v1"
#define PLAYER_URL API "/me/player"
#define VOL_CACHE_US (10 * 1000000LL)
#define IO_WAIT_SCRIPT_MS 10000
#define TRACK_SKIP_MAX 5          /* ticks of the "track" dial mode turned into next/previous per flush */
#define TRACK_REFETCH_DELAY_MS 500
#define FIXED_MAX 8
#define WORKER_STACK 12288
#define POLL_IO_WAIT_MS 300       /* the poll never queues behind a long operation: it simply tries again a moment later */
#define TL_IO_WAIT_MS 6000
#define TL_ERR_SHOW_MS 3000
#define NEEDS_SCAN_MS 2000
#define OEMBED_MAX (16 * 1024)
#define LISTS_RETRY_MS 60000

static const svc_service_t SPOTIFY;   /* defined at the bottom */
static SemaphoreHandle_t s_cache_lock;
static StaticSemaphore_t s_cache_lock_buf;   /* static: spotify_init() cannot fail for lack of memory (registration is needed to validate saved configs) */
#define CACHE_LOCK()   xSemaphoreTake(s_cache_lock, portMAX_DELAY)
#define CACHE_UNLOCK() xSemaphoreGive(s_cache_lock)

/* ---- caches (s_cache_lock) ---- */
static spotify_np_t s_np;
static bool s_np_valid;
static bool s_np_dropped;   /* since the last poll that worked: the screen may show that the state is not known */
static int64_t s_np_us;
static int64_t s_np_read_us;    /* when s_np was read from Spotify (s_np_us also moves with a volume change) */
static uint32_t s_np_gen;                    /* services_link_gen() when s_np was read: a cache of an older link is never used */
static spotify_playlist_t *s_pl;             /* PSRAM, SPOTIFY_PLAYLISTS_MAX entries (allocated on the first fetch) */
static int s_npl = -1;                       /* -1 = not loaded */
static int64_t s_pl_ms;                      /* when it was read */
static spotify_cover_t *s_covers;            /* PSRAM, SPOTIFY_COVERS_MAX entries; NULL = no memory */
static uint32_t s_covers_clock;
static spotify_device_t s_dev[SPOTIFY_DEVICES_MAX];
static int s_ndev = -1;
static char s_applied[SVC_NAME_MAX];                   /* name of the playlist the dial applied last */
/* Identity (playlist URI / device id) of the candidate each dial binding (page + knob, SVC_DIAL_KEY) last SHOWED from a shared
 * list (see spotify_core.h). apply() resolves the shown identity again and aborts when it is gone or was never recorded. */
static spotify_cand_t s_cand[SVC_DIAL_KEYS];

void spotify_last_error(char *out, size_t len)
{
    svc_last_error(&SPOTIFY, out, len);
}

/* The list of the players was read before: none of them is the one that plays now. CACHE_LOCK held. */
static void forget_active(void)
{
    for (int i = 0; i < s_ndev; i++) {
        s_dev[i].active = false;
    }
}

/* REQ-0062: Spotify said that there is no player to control. Known at once, without asking for the state. */
static void set_noactive(void)
{
    const uint32_t gen = services_link_gen(&SPOTIFY);
    CACHE_LOCK();
    memset(&s_np, 0, sizeof(s_np));
    s_np.volume = -1;
    s_np.progress_ms = s_np.duration_ms = -1;
    s_np_valid = true;
    s_np_dropped = true;   /* the next poll redraws, also when it reads the same as the last one */
    s_np_us = s_np_read_us = esp_timer_get_time();
    s_np_gen = gen;
    forget_active();
    CACHE_UNLOCK();
}

static void err_noactive(void)
{
    svc_set_error(&SPOTIFY, "再生中のデバイスがありません (Spotify アプリで一度再生してください: NO_ACTIVE_DEVICE)");
}

/* ---------------------------------------------------------------- HTTP helpers */

/* Map an HTTP status to a result (and a Japanese message). 2xx -> ESP_OK. */
static int s_ra429 = -2;   /* Retry-After of the last 429 answer (-1: header absent / unknown), -2: the last request was no 429 */

static spotify_poll_t s_poll;      /* s_cache_lock */
static int64_t s_back_off_ms;      /* s_cache_lock: neither the lists nor the pictures are asked for before this */

/* Spotify asked for a pause (a 429), whoever sent the request: nothing is asked for in the background until then. What the user does is still
 * sent. gen: services_link_gen() from before the request; the pause of an account that is gone is not one of the new one. */
static void back_off(const svc_resp_t *r, uint32_t gen)
{
    if (r->status != 429) {
        return;
    }
    const int64_t now = esp_timer_get_time() / 1000, until = now + spotify_retry_ms(r->retry_after > 0 ? r->retry_after : -1);
    CACHE_LOCK();
    if (gen == services_link_gen(&SPOTIFY)) {
        s_back_off_ms = until > s_back_off_ms ? until : s_back_off_ms;
        spotify_poll_back_off(&s_poll, now, r->retry_after);
    }
    CACHE_UNLOCK();
}

/* Every request with the token of the user. */
static esp_err_t api(svc_http_method_t m, const char *url, const char *body, svc_resp_t *r)
{
    const uint32_t gen = services_link_gen(&SPOTIFY);
    const esp_err_t e = svc_api_call(&SPOTIFY, m, url, body ? "application/json" : NULL, body, r);
    back_off(r, gen);
    return e;
}

static int s_http_status;   /* HTTP status of the last request, 0 = no answer (read with the io lock held) */

static esp_err_t status_to_err(const svc_resp_t *r)
{
    __atomic_store_n(&s_http_status, r->status, __ATOMIC_RELEASE);
    __atomic_store_n(&s_ra429, r->status == 429 ? r->retry_after : -2, __ATOMIC_RELEASE);
    if (r->status >= 200 && r->status < 300) {
        svc_clear_error(&SPOTIFY);
        return ESP_OK;
    }
    char reason[64], r40[41];
    svc_parse_api_error(r->body, reason, sizeof(reason));
    svc_utf8_copy(r40, sizeof(r40), reason);   /* cut at a character boundary (%.40s could leave half a character) */
    char msg[256];
    esp_err_t e = ESP_FAIL;
    switch (r->status) {
    case 401:
        strlcpy(msg, "認証に失敗しました。「連携」タブから再連携してください", sizeof(msg));
        e = ESP_ERR_INVALID_STATE;
        break;
    case 403:
        snprintf(msg, sizeof(msg), "操作が許可されていません (Premium が必要 / デバイス非対応: %s)", r40);
        break;
    case 404:
        if (!strcmp(reason, "NO_ACTIVE_DEVICE") || !reason[0]) {
            if (reason[0]) {
                set_noactive();
            }
            err_noactive();
            return ESP_ERR_NOT_FOUND;
        }
        snprintf(msg, sizeof(msg), "見つかりません (HTTP 404 %s)", r40);
        e = ESP_ERR_NOT_FOUND;
        break;
    case 429:
        char wait[48];
        svc_retry_after_text(r->retry_after, wait, sizeof(wait));
        snprintf(msg, sizeof(msg), "Spotify のレート制限中です (%s)", wait);
        break;
    default:
        snprintf(msg, sizeof(msg), "Spotify エラー (HTTP %d %s)", r->status, r40);
        break;
    }
    svc_set_error(&SPOTIFY, msg);
    return e;
}

/* method + url (absolute) with token handling. On ESP_OK (HTTP 2xx) r holds the answer; otherwise r is freed. */
static esp_err_t call(svc_http_method_t m, const char *url, const char *body, svc_resp_t *r)
{
    __atomic_store_n(&s_http_status, 0, __ATOMIC_RELEASE);
    esp_err_t e = api(m, url, body, r);
    if (e != ESP_OK) {
        __atomic_store_n(&s_ra429, r->status == 429 ? r->retry_after : -2, __ATOMIC_RELEASE);   /* no token */
        return e;
    }
    e = status_to_err(r);
    if (e != ESP_OK) {
        svc_resp_free(r);
    }
    return e;
}

static esp_err_t simple(svc_http_method_t m, const char *url, const char *body)
{
    svc_resp_t r;
    esp_err_t e = call(m, url, body, &r);
    if (e == ESP_OK) {
        svc_resp_free(&r);
    }
    return e;
}

static esp_err_t player(svc_http_method_t m, const char *suffix, const char *body)
{
    char url[256];
    snprintf(url, sizeof(url), PLAYER_URL "%s", suffix);
    return simple(m, url, body);
}

/* Fetch GET /me/player into np (active == false for 204) and into the cache. */
static esp_err_t fetch_state(spotify_np_t *out)
{
    spotify_np_t np;
    svc_resp_t r;
    uint32_t gen = services_link_gen(&SPOTIFY);
    esp_err_t e = call(SVC_HTTP_GET, PLAYER_URL "?additional_types=episode", NULL, &r);
    if (e != ESP_OK) {
        return e;
    }
    if (r.status == 200 && r.len > 0) {
        if (!spotify_parse_player(r.body, &np)) {
            svc_resp_free(&r);
            svc_set_error(&SPOTIFY, "Spotify の応答を解釈できません");
            return ESP_ERR_INVALID_RESPONSE;
        }
    } else {
        memset(&np, 0, sizeof(np));
        np.volume = -1;
        np.progress_ms = np.duration_ms = -1;
    }
    svc_resp_free(&r);
    CACHE_LOCK();
    s_np = np;
    s_np_valid = true;
    s_np_us = s_np_read_us = esp_timer_get_time();
    s_np_gen = gen;
    if (!np.active) {
        forget_active();
    }
    CACHE_UNLOCK();
    if (out) {
        *out = np;
    }
    return ESP_OK;
}

/* An operation makes s_np wrong: it is read again. CACHE_LOCK held. */
static void np_drop(void)
{
    s_np_valid = false;
    s_np_dropped = true;
}

static void cache_volume(int v, uint32_t gen)
{
    CACHE_LOCK();
    if (s_np_valid && s_np_gen == gen) {
        s_np.volume = v;
        s_np_us = esp_timer_get_time();   /* only after a PUT that succeeded: skipped (already at 0 / 100) steps never refresh it */
    } else {
        np_drop();   /* a snapshot of another link must not be revived (and shown) by a volume write: re-read instead */
    }
    CACHE_UNLOCK();
}

static esp_err_t volume_put(int v)
{
    char path[64];
    snprintf(path, sizeof(path), "/volume?volume_percent=%d", v);
    uint32_t gen = services_link_gen(&SPOTIFY);
    esp_err_t e = player(SVC_HTTP_PUT, path, NULL);
    if (e == ESP_OK) {
        cache_volume(v, gen);
    } else {
        CACHE_LOCK();
        if (!s_np_valid || s_np.active) {
            np_drop();   /* unknown now: re-read next time; else known: no player (set_noactive()) */
        }
        CACHE_UNLOCK();
    }
    return e;
}

/* Current volume: our own last known value for a few seconds (knob rotation sends many steps), else read it back.
 * -1 + error text when there is no active device / the device has no volume control. */
static esp_err_t current_volume(int *vol)
{
    CACHE_LOCK();
    bool fresh = s_np_valid && s_np.active && s_np.volume >= 0 && esp_timer_get_time() - s_np_us < VOL_CACHE_US &&
                 s_np_gen == services_link_gen(&SPOTIFY);   /* an unlink / client id change invalidates it */
    int v = s_np.volume;
    CACHE_UNLOCK();
    if (fresh) {
        *vol = v;
        return ESP_OK;
    }
    spotify_np_t np;
    esp_err_t e = fetch_state(&np);
    if (e != ESP_OK) {
        return e;
    }
    if (!np.active) {
        err_noactive();
        return ESP_ERR_NOT_FOUND;
    }
    if (np.volume < 0) {
        svc_set_error(&SPOTIFY, "このデバイスは音量を変更できません");
        return ESP_ERR_NOT_SUPPORTED;
    }
    *vol = np.volume;
    return ESP_OK;
}

static esp_err_t fetch_devices(void)
{
    svc_resp_t r;
    esp_err_t e = call(SVC_HTTP_GET, PLAYER_URL "/devices", NULL, &r);
    if (e != ESP_OK) {
        return e;
    }
    spotify_device_t tmp[SPOTIFY_DEVICES_MAX];
    int n = spotify_parse_devices(r.body, tmp, SPOTIFY_DEVICES_MAX);
    svc_resp_free(&r);
    if (n < 0) {
        svc_set_error(&SPOTIFY, "Spotify の応答を解釈できません");
        return ESP_ERR_INVALID_RESPONSE;
    }
    CACHE_LOCK();
    memcpy(s_dev, tmp, sizeof(tmp[0]) * (size_t)n);
    s_ndev = n;
    CACHE_UNLOCK();
    return ESP_OK;
}

/* A candidate is on a side screen (s_cache_lock held). */
static bool choosing(void)
{
    for (int k = 0; k < SVC_DIAL_KEYS; k++) {
        if (s_cand[k].valid) {
            return true;
        }
    }
    return false;
}

/* Playlists are read in pages of SPOTIFY_PLAYLISTS_PAGE (a page of 50 can exceed the response buffer) and parsed one page at a
 * time, up to SPOTIFY_PLAYLISTS_MAX in total. The list lives in PSRAM. background: nobody asked for it, so it does not replace a list that
 * somebody chooses from (the candidates would move under the knob). */
static esp_err_t fetch_playlists(bool background)
{
    spotify_playlist_t *tmp = heap_caps_malloc(sizeof(*tmp) * SPOTIFY_PLAYLISTS_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp) {
        return ESP_ERR_NO_MEM;
    }
    int n = 0;
    for (int offset = 0; n < SPOTIFY_PLAYLISTS_MAX; offset += SPOTIFY_PLAYLISTS_PAGE) {
        char url[96];
        snprintf(url, sizeof(url), API "/me/playlists?limit=%d&offset=%d", SPOTIFY_PLAYLISTS_PAGE, offset);
        svc_resp_t r;
        esp_err_t e = call(SVC_HTTP_GET, url, NULL, &r);
        if (e != ESP_OK) {
            free(tmp);
            return e;
        }
        int got = spotify_parse_playlists(r.body, tmp + n, SPOTIFY_PLAYLISTS_MAX - n);
        bool more = got >= 0 && spotify_playlists_more(r.body);
        svc_resp_free(&r);
        if (got < 0) {
            free(tmp);
            svc_set_error(&SPOTIFY, "Spotify の応答を解釈できません");
            return ESP_ERR_INVALID_RESPONSE;
        }
        n += got;
        if (!more) {
            break;
        }
    }
    CACHE_LOCK();
    if (background && choosing()) {   /* somebody began while this was read */
        CACHE_UNLOCK();
        free(tmp);
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_pl) {
        s_pl = heap_caps_malloc(sizeof(*s_pl) * SPOTIFY_PLAYLISTS_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_pl) {
        memcpy(s_pl, tmp, sizeof(tmp[0]) * (size_t)n);
        s_npl = n;
        s_pl_ms = esp_timer_get_time() / 1000;
    }
    CACHE_UNLOCK();
    free(tmp);   /* heap_caps memory is released with free() as well */
    return s_pl ? ESP_OK : ESP_ERR_NO_MEM;
}

/* Picture and name of a playlist / album / artist ("" = not known). First the Web API, which also knows the private playlists of the user;
 * it does not give out the playlists made by Spotify, so then oEmbed, which needs no token. Not an error of the user's: no error text.
 * Returns the pause Spotify asks for after a 429, else 0. The io lock is held, for 15 seconds at most as for any other request. */
static int fetch_cover(const char *uri, char *name, size_t name_cap, char *art, size_t art_cap)
{
    char id[32], url[200] = "";
    const int64_t deadline = esp_timer_get_time() + 15 * 1000000LL;
    name[0] = art[0] = 0;
    if (spotify_playlist_id(uri, id, sizeof(id))) {
        snprintf(url, sizeof(url), API "/playlists/%s?fields=name,images(url,width)", id);
    } else if (spotify_context_kind(uri, id, sizeof(id)) == SPOTIFY_CTX_ALBUM) {
        spotify_album_art_url(id, url, sizeof(url));
    }
    svc_resp_t r;
    if (url[0]) {
        const esp_err_t e = api(SVC_HTTP_GET, url, NULL, &r);   /* with an error the status is 0, or 429: no token */
        const int status = r.status, after = r.retry_after;
        if (e == ESP_OK && status == 200) {
            spotify_parse_name(r.body, name, name_cap);
            spotify_parse_album_art(r.body, art, art_cap);   /* the same "images" */
        }
        svc_resp_free(&r);
        if (status == 429) {
            return spotify_retry_ms(after > 0 ? after : -1);
        }
        if (art[0]) {
            return 0;
        }
    }
    if (!spotify_oembed_url(uri, url, sizeof(url)) || esp_timer_get_time() >= deadline ||
        svc_http_get_limited(url, OEMBED_MAX, deadline, &r) != ESP_OK) {
        return 0;
    }
    back_off(&r, services_link_gen(&SPOTIFY));
    const int retry = r.status == 429 ? spotify_retry_ms(r.retry_after > 0 ? r.retry_after : -1) : 0;
    if (r.status == 200) {
        char title[SVC_NAME_MAX];
        spotify_parse_oembed(r.body, title, sizeof(title), art, art_cap);
        if (!name[0]) {
            svc_utf8_copy(name, name_cap, title);
        }
    }
    svc_resp_free(&r);
    return retry;
}

/* ---------------------------------------------------------------- operations */

static int cfg_int(const svc_mode_t *m, const cJSON *cfg, const char *name)
{
    const svc_param_t *p = svc_find_param(m->params, m->nparams, name);
    return p ? svc_param_int(cfg, p) : 0;
}

static esp_err_t play_uri(const char *norm, bool context)
{
    char *body = context ? spotify_body_play_context(norm) : spotify_body_play_uri(norm);
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t e = player(SVC_HTTP_PUT, "/play", body);
    free(body);
    return e;
}

static esp_err_t transfer_to(const spotify_device_t *d)
{
    char *body = spotify_body_transfer(d->id);
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t e = player(SVC_HTTP_PUT, "", body);
    free(body);
    if (e == ESP_OK) {
        CACHE_LOCK();
        for (int i = 0; i < s_ndev; i++) {   /* the transferred device is the active one now */
            s_dev[i].active = !strcmp(s_dev[i].id, d->id);
        }
        np_drop();
        CACHE_UNLOCK();
    }
    return e;
}

/* The state that a toggle starts from: what the keys show, when that was read a moment ago, else Spotify is asked. */
static esp_err_t state_to_toggle(spotify_np_t *np)
{
    CACHE_LOCK();
    const bool fresh = s_np_valid && s_np.active && s_np_gen == services_link_gen(&SPOTIFY) &&
                       esp_timer_get_time() - s_np_read_us < (SPOTIFY_POLL_MS + 1000) * 1000LL;   /* + the poll that is on its way */
    *np = s_np;
    CACHE_UNLOCK();
    return fresh ? ESP_OK : fetch_state(np);
}

static int exec_op(const svc_service_t *s, const char *op, const cJSON *p)
{
    (void)s;
    spotify_np_t np;
    esp_err_t e;
    if (!strcmp(op, "play")) {
        return player(SVC_HTTP_PUT, "/play", NULL);
    }
    if (!strcmp(op, "pause")) {
        return player(SVC_HTTP_PUT, "/pause", NULL);
    }
    if (!strcmp(op, "next")) {
        return player(SVC_HTTP_POST, "/next", NULL);
    }
    if (!strcmp(op, "prev")) {
        return player(SVC_HTTP_POST, "/previous", NULL);
    }
    if (!strcmp(op, "play_pause")) {
        e = state_to_toggle(&np);
        if (e != ESP_OK) {
            return e;
        }
        /* nothing active: a plain "play" resumes the last device or answers NO_ACTIVE_DEVICE (404) */
        return (np.active && np.is_playing) ? player(SVC_HTTP_PUT, "/pause", NULL) : player(SVC_HTTP_PUT, "/play", NULL);
    }
    if (!strcmp(op, "volume_set")) {
        const cJSON *v = cJSON_GetObjectItem(p, "value");
        return volume_put(spotify_clamp_volume(cJSON_IsNumber(v) ? (int)v->valuedouble : 0));
    }
    if (!strcmp(op, "volume_up") || !strcmp(op, "volume_down")) {
        const svc_param_t *sp = svc_find_param(svc_find_op(&SPOTIFY, op)->params, 1, "step");
        int step = svc_param_int(p, sp);
        int cur;
        e = current_volume(&cur);
        if (e != ESP_OK) {
            return e;
        }
        int next = spotify_volume_step(cur, !strcmp(op, "volume_up") ? step : -step);
        if (next == cur) {
            return ESP_OK;   /* already at 0 / 100 */
        }
        return volume_put(next);
    }
    if (!strcmp(op, "shuffle") || !strcmp(op, "repeat")) {
        e = state_to_toggle(&np);
        if (e != ESP_OK) {
            return e;
        }
        if (!np.active) {
            err_noactive();
            return ESP_ERR_NOT_FOUND;
        }
        char path[64];
        if (!strcmp(op, "shuffle")) {
            snprintf(path, sizeof(path), "/shuffle?state=%s", np.shuffle ? "false" : "true");
        } else {
            snprintf(path, sizeof(path), "/repeat?state=%s", spotify_repeat_next(np.repeat));
        }
        return player(SVC_HTTP_PUT, path, NULL);
    }
    if (!strcmp(op, "play_track") || !strcmp(op, "play_playlist")) {
        bool ctx = !strcmp(op, "play_playlist");
        char norm[SPOTIFY_URI_MAX], msg[96] = "";
        if (!spotify_normalize_uri(svc_param_str(p, "uri"), ctx ? SPOTIFY_T_CONTEXT : SPOTIFY_T_PLAYABLE, norm, sizeof(norm), msg, sizeof(msg))) {
            svc_set_error(&SPOTIFY, msg);
            return ESP_ERR_INVALID_ARG;
        }
        return play_uri(norm, ctx);
    }
    if (!strcmp(op, "transfer_device")) {
        const char *q = svc_param_str(p, "device");
        e = fetch_devices();
        if (e != ESP_OK) {
            return e;
        }
        spotify_device_t d = { 0 };
        CACHE_LOCK();
        int i = spotify_find_device(s_dev, s_ndev, q);
        if (i >= 0) {
            d = s_dev[i];
        }
        CACHE_UNLOCK();
        if (i < 0) {
            char msg[160], q48[49];
            svc_utf8_copy(q48, sizeof(q48), q ? q : "");
            snprintf(msg, sizeof(msg), "デバイス「%s」が見つかりません (起動しているか、名前を確認してください)", q48);
            svc_set_error(&SPOTIFY, msg);
            return ESP_ERR_NOT_FOUND;
        }
        return transfer_to(&d);
    }
    return ESP_ERR_INVALID_ARG;
}

esp_err_t spotify_now_playing(spotify_np_t *np, char *err, size_t err_len)
{
    if (err && err_len) {
        err[0] = 0;
    }
    if (!np) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t e = svc_io_lock(&SPOTIFY, IO_WAIT_SCRIPT_MS);
    if (e == ESP_OK) {
        e = fetch_state(np);
        if (e != ESP_OK && err && err_len) {
            svc_op_error(&SPOTIFY, err, err_len);   /* this call's own reason, read with the io lock still held */
        }
        svc_io_unlock(&SPOTIFY);
    } else if (err && err_len) {
        strlcpy(err, "別のリクエストを処理中です (しばらくして再試行してください)", err_len);
    }
    if (e != ESP_OK) {
        memset(np, 0, sizeof(*np));
        np->volume = -1;
    }
    return e;
}


/* ---------------------------------------------------------------- now-playing poll, key faces, track list page */

static spotify_np_t s_np_shown;                /* the player state the last redraw was requested for (worker only, under s_cache_lock) */
static bool s_np_shown_valid;
static uint32_t s_cand_gen[SVC_DIAL_KEYS];     /* services_link_gen() when the candidate of that binding was shown (s_cache_lock) */
static uint32_t s_seen_link_gen;               /* worker: the link generation the caches below belong to */
static TaskHandle_t s_worker;
static volatile bool s_redraw_dirty;           /* a redraw request failed (event queue full): the worker asks again */

#define GREEN_R 0x1D
#define GREEN_G 0xB9
#define GREEN_B 0x54

static int64_t mono_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void wake_worker(void)
{
    if (s_worker) {
        xTaskNotifyGive(s_worker);
    }
}

/* Whatever changed the player state / the generated page: redraw keys and side screens (never blocks). */
static void ui_changed(void)
{
    if (config_request_redraw() != ESP_OK) {
        s_redraw_dirty = true;
        wake_worker();
    }
    services_dial_redraw();
}

/* A command went out: look at the player again shortly (Spotify reports the old state for a moment). */
static void poll_kick(void)
{
    CACHE_LOCK();
    spotify_poll_kick(&s_poll, mono_ms(), SPOTIFY_POLL_KICK_MS);
    CACHE_UNLOCK();
    wake_worker();
}

void spotify_network_ready(void)
{
    if (!s_worker) {
        return;   /* not started (yet): the worker's first poll runs after the IP anyway */
    }
    poll_kick();   /* the first poll waited for the IP: do it now */
}

static spotify_asked_t s_asked;   /* s_cache_lock */

/* s_np as the keys show it (s_cache_lock held). */
static spotify_np_t np_pressed(void)
{
    spotify_np_t np = s_np;
    spotify_asked_apply(&s_asked, &np);
    return np;
}

static const char *op_of_key(const char *op)
{
    return !strcmp(op, "now_playing") ? "play_pause" : op;   /* the cover key: a tap toggles play / pause */
}

static void sp_queued(const svc_service_t *s, const char *op, bool on)
{
    (void)s;
    CACHE_LOCK();
    const bool changed = spotify_asked(&s_asked, op_of_key(op), on);
    CACHE_UNLOCK();
    if (changed) {
        ui_changed();   /* at the end: when it failed, the old state is back */
    }
}

/* After a successful command: the state is what the keys show already (the poll confirms it), then poll again soon. */
static void optimistic(const char *op)
{
    CACHE_LOCK();
    spotify_asked_done(&s_asked, op);
    if (s_np_valid) {
        spotify_op_expect(op, &s_np);   /* the state that exec_op() acted on; it does not get any younger: the rest of it was not read */
    }
    CACHE_UNLOCK();
    poll_kick();
    ui_changed();
}

/* ---- track list page (generated virtual page of keys; see docs/SPOTIFY.md) ---- */

typedef struct {
    bool active, loading;
    spotify_ctx_kind_t kind;
    char ctx[SPOTIFY_URI_MAX];
    char id[32];
    char album_art[SVC_IMG_URL_MAX];            /* albums: one cover for every track */
    int page, total, n;                         /* page: shown (0-based), total: tracks in the list (-1 unknown), n: tracks on the page */
    spotify_track_t t[SPOTIFY_TL_PER_PAGE];
    int pending_delta;                          /* rotation not yet applied */
    int play_req;                               /* key of the pressed track, -1 none */
    char play_uri[SPOTIFY_URI_MAX];             /* the track that key showed when it was pressed (the page may be replaced before the worker runs) */
    uint32_t gen;                               /* services_link_gen() the list belongs to: another link / client id closes it */
    uint32_t seq;                               /* bumped each time a page is committed (tl_load_page) */
    uint32_t drawn_seq[SPOTIFY_TL_PER_PAGE];    /* per track key: the seq of the page its last tl_vp_key() render came from (0 = never) */
    int fail_idx;                               /* key to show with a warning icon until fail_until_ms (-1 none) */
    int64_t fail_until_ms;
} tl_t;
static tl_t s_tl;                               /* s_cache_lock */
_Static_assert(SPOTIFY_SONGS_PAGE >= SPOTIFY_TL_PER_PAGE, "s_tl_tmp serves both lists");
static spotify_track_t s_tl_tmp[SPOTIFY_SONGS_PAGE];   /* parse buffer: only used with the io lock held */
static int s_tl_variant;                        /* playlists: 0 = /tracks, 1 = /items (whichever the API answered) */

static void tl_close(void)
{
    CACHE_LOCK();
    bool was = s_tl.active;
    s_tl.active = false;
    s_tl.pending_delta = 0;
    s_tl.play_req = -1;
    s_tl.play_uri[0] = 0;
    CACHE_UNLOCK();
    if (was) {
        ui_changed();
    }
}

/* Is the track list shown? A list of another link (unlinked / re-linked / client id changed) is closed here, whoever asks. */
static bool tl_active(void)
{
    CACHE_LOCK();
    bool a = s_tl.active;
    uint32_t g = s_tl.gen;
    CACHE_UNLOCK();
    if (a && g != services_link_gen(&SPOTIFY)) {
        tl_close();
        return false;
    }
    return a;
}

/* Read `limit` tracks of a playlist / album into s_tl_tmp (io lock held). album_art: cover of an album, filled in when it is "". missing: set
 * when the answer came without any tracks field (not given out for this playlist). */
static esp_err_t fetch_tracks(spotify_ctx_kind_t kind, const char *id, int offset, int limit, char *album_art, int *n, int *total, bool *missing)
{
    char url[400];
    svc_resp_t r = { 0 };
    esp_err_t e = ESP_FAIL;
    int variant = kind == SPOTIFY_CTX_PLAYLIST ? s_tl_variant : 0;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!spotify_tracks_url(kind, id, offset, limit, variant, url, sizeof(url))) {
            return ESP_ERR_INVALID_ARG;
        }
        e = call(SVC_HTTP_GET, url, NULL, &r);
        const int st = __atomic_load_n(&s_http_status, __ATOMIC_ACQUIRE);
        if (e == ESP_OK || kind != SPOTIFY_CTX_PLAYLIST || attempt > 0 || !(st == 403 || st == 404 || st == 410)) {
            break;   /* only a 403 / 404 / 410 on one endpoint name tries the other one */
        }
        variant = !variant;
    }
    if (e != ESP_OK) {
        return e;
    }
    if (kind == SPOTIFY_CTX_PLAYLIST) {
        s_tl_variant = variant;
    }
    if (missing) {
        *missing = spotify_songs_missing(r.body);
    }
    *n = spotify_parse_tracklist(r.body, kind == SPOTIFY_CTX_ALBUM, s_tl_tmp, limit, total);
    svc_resp_free(&r);
    if (*n < 0) {
        svc_set_error(&SPOTIFY, "Spotify の応答を解釈できません");
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (kind == SPOTIFY_CTX_ALBUM) {
        if (!album_art[0] && spotify_album_art_url(id, url, sizeof(url)) && call(SVC_HTTP_GET, url, NULL, &r) == ESP_OK) {
            spotify_parse_album_art(r.body, album_art, SVC_IMG_URL_MAX);
            svc_resp_free(&r);
        }
        for (int i = 0; i < *n; i++) {
            strlcpy(s_tl_tmp[i].art, album_art, sizeof(s_tl_tmp[i].art));
        }
    }
    return ESP_OK;
}

/* Load page `page` of the list (io lock held). On success s_tl shows it. */
static esp_err_t tl_load_page(int page)
{
    spotify_ctx_kind_t kind;
    char id[32], art[SVC_IMG_URL_MAX];
    CACHE_LOCK();
    kind = s_tl.kind;
    strlcpy(id, s_tl.id, sizeof(id));
    strlcpy(art, s_tl.album_art, sizeof(art));
    CACHE_UNLOCK();
    int n = 0, total = -1;
    esp_err_t e = fetch_tracks(kind, id, spotify_tl_offset(page), SPOTIFY_TL_PER_PAGE, art, &n, &total, NULL);
    if (e != ESP_OK) {
        return e;
    }
    CACHE_LOCK();
    if (s_tl.gen != services_link_gen(&SPOTIFY)) {   /* re-linked while the page was loading: it belongs to the old account */
        CACHE_UNLOCK();
        return ESP_ERR_INVALID_STATE;
    }
    memcpy(s_tl.t, s_tl_tmp, sizeof(s_tl_tmp[0]) * (size_t)n);
    s_tl.n = n;
    s_tl.page = page;
    if (total >= 0) {
        s_tl.total = total;
    }
    strlcpy(s_tl.album_art, art, sizeof(s_tl.album_art));
    s_tl.loading = false;
    s_tl.seq++;   /* touches stay ignored until tl_vp_key() has rendered this page on the key */
    CACHE_UNLOCK();
    ui_changed();
    return ESP_OK;
}

/* exec("track_list_page"), io lock held (actions worker). */
static esp_err_t tl_open(const cJSON *p)
{
    char ctx[SPOTIFY_URI_MAX] = "", msg[96];
    if (!s_worker) {   /* the page is driven by the worker: without it key presses and paging would do nothing */
        svc_set_error(&SPOTIFY, "曲リストは利用できません (バックグラウンドタスクを起動できませんでした)");
        return ESP_ERR_NOT_SUPPORTED;
    }
    uint32_t gen = services_link_gen(&SPOTIFY);   /* read before anything is fetched: a link change in between invalidates the list */
    const char *u = svc_param_str(p, "uri");
    if (u && u[0]) {
        if (!spotify_normalize_uri(u, SPOTIFY_T_CONTEXT, ctx, sizeof(ctx), msg, sizeof(msg))) {
            svc_set_error(&SPOTIFY, msg);
            return ESP_ERR_INVALID_ARG;
        }
    } else {
        spotify_np_t np;
        esp_err_t e = fetch_state(&np);
        if (e != ESP_OK) {
            return e;
        }
        if (!np.active) {
            err_noactive();
            return ESP_ERR_NOT_FOUND;
        }
        strlcpy(ctx, np.context_uri, sizeof(ctx));
    }
    char id[32];
    spotify_ctx_kind_t kind = spotify_context_kind(ctx, id, sizeof(id));
    if (kind == SPOTIFY_CTX_NONE) {
        svc_set_error(&SPOTIFY, "再生中のプレイリスト / アルバムがありません (曲リストはプレイリストとアルバムに対応)");
        return ESP_ERR_NOT_SUPPORTED;
    }
    CACHE_LOCK();
    memset(&s_tl, 0, sizeof(s_tl));
    s_tl.active = true;
    s_tl.loading = true;
    s_tl.kind = kind;
    strlcpy(s_tl.ctx, ctx, sizeof(s_tl.ctx));
    strlcpy(s_tl.id, id, sizeof(s_tl.id));
    s_tl.total = -1;
    s_tl.play_req = -1;
    s_tl.fail_idx = -1;
    s_tl.gen = gen;
    CACHE_UNLOCK();
    ui_changed();   /* the page appears at once, with a loading symbol */
    esp_err_t e = tl_load_page(0);
    if (e != ESP_OK) {
        tl_close();
    } else {
        wake_worker();
    }
    return e;
}

/* Worker: apply rotation (page change) and a track press. */
static void tl_work(void)
{
    int delta, play, page, pages;
    char ctx[SPOTIFY_URI_MAX], uri[SPOTIFY_URI_MAX];
    CACHE_LOCK();
    if (!s_tl.active) {
        CACHE_UNLOCK();
        return;
    }
    delta = s_tl.pending_delta;
    play = s_tl.play_req;
    s_tl.pending_delta = 0;
    s_tl.play_req = -1;
    pages = spotify_tl_pages(s_tl.total);
    page = spotify_tl_wrap(s_tl.page, delta, pages);
    strlcpy(ctx, s_tl.ctx, sizeof(ctx));
    uri[0] = 0;
    if (play >= 0 && s_tl.play_uri[0]) {
        strlcpy(uri, s_tl.play_uri, sizeof(uri));   /* the track that was on the key when it was pressed */
    }
    s_tl.play_uri[0] = 0;
    uint32_t tl_gen = s_tl.gen;
    if (delta && page != s_tl.page) {
        s_tl.loading = true;
    } else {
        delta = 0;
    }
    CACHE_UNLOCK();
    if (delta) {
        ui_changed();
        esp_err_t e = svc_io_lock(&SPOTIFY, TL_IO_WAIT_MS);
        if (e == ESP_OK) {
            e = tl_load_page(page);
            svc_io_unlock(&SPOTIFY);
        }
        if (e != ESP_OK) {
            CACHE_LOCK();
            s_tl.loading = false;   /* the old page stays; the error is in the Web UI status */
            CACHE_UNLOCK();
            ui_changed();
        }
    }
    if (uri[0]) {
        char *body = spotify_body_play_offset(ctx, uri);
        esp_err_t e = body ? svc_io_lock(&SPOTIFY, TL_IO_WAIT_MS) : ESP_ERR_NO_MEM;
        if (body && e == ESP_OK) {
            /* the link of the list must still be the current one (checked with the io lock held: no re-link can start meanwhile) */
            e = tl_gen == services_link_gen(&SPOTIFY) ? player(SVC_HTTP_PUT, "/play", body) : ESP_ERR_INVALID_STATE;
            svc_io_unlock(&SPOTIFY);
        }
        free(body);
        CACHE_LOCK();
        if (e == ESP_OK) {
            strlcpy(s_np.track_uri, uri, sizeof(s_np.track_uri));   /* highlight it at once */
            s_tl.fail_idx = -1;
        } else {
            s_tl.fail_idx = play;
            s_tl.fail_until_ms = mono_ms() + TL_ERR_SHOW_MS;
        }
        CACHE_UNLOCK();
        if (e == ESP_OK) {
            poll_kick();
        }
        ui_changed();
    }
}

static bool tl_vp_active(void)
{
    return tl_active();
}

static bool tl_vp_key(int idx, uint16_t *img, svc_face_t *out)
{
    spotify_track_t t;
    char cur[SPOTIFY_URI_MAX];
    bool loading, failed = false;
    int n, page, pages, ti = -1;
    CACHE_LOCK();
    n = s_tl.n;
    loading = s_tl.loading;
    page = s_tl.page;
    pages = spotify_tl_pages(s_tl.total);
    strlcpy(cur, s_np_valid ? s_np.track_uri : "", sizeof(cur));
    spotify_key_role_t role = spotify_tl_key_role(idx, n, &ti);
    memset(&t, 0, sizeof(t));
    if (role == SPOTIFY_KEY_TRACK) {
        t = s_tl.t[ti];
        s_tl.drawn_seq[ti] = s_tl.seq;   /* this render shows the committed page (a failed draw is redone, which sets it again) */
        failed = s_tl.fail_idx == ti && mono_ms() < s_tl.fail_until_ms;
    }
    CACHE_UNLOCK();
    uint32_t h = 2166136261u;
#define MIX(p, len) do { const unsigned char *q_ = (const unsigned char *)(p); for (size_t i_ = 0; i_ < (size_t)(len); i_++) h = (h ^ q_[i_]) * 16777619u; } while (0)
    if (role == SPOTIFY_KEY_BACK) {
        out->icon = "arrow-left";
        spotify_tl_page_text(page, pages, out->caption, sizeof(out->caption));
        out->has_bg = true;
        out->bg565 = 0x0000;
        MIX("B", 1);
        MIX(out->caption, strlen(out->caption));
        MIX(&loading, 1);
        out->sig = h;
        return true;
    }
    if (role != SPOTIFY_KEY_TRACK) {
        if (loading && idx == 0) {
            out->icon = "refresh-cw";
            out->has_bg = true;
            out->bg565 = 0x0000;
            out->sig = 0x4C4F4144u;   /* "LOAD" */
            return true;
        }
        return false;   /* blank */
    }
    svc_utf8_copy(out->caption, sizeof(out->caption), t.title);
    out->name = true;
    out->has_bg = true;
    out->bg565 = 0x0000;
    bool playing = cur[0] && !strcmp(cur, t.uri);
    out->playing = playing;
    if (failed) {
        out->icon = "triangle-alert";
    } else {   /* a note in the place of a picture that is not there (yet) */
        out->cover = true;
        out->has_image = t.art[0] && svc_image_get(t.art, img);
    }
    if (playing || failed) {
        out->has_fg = true;
        out->fg[0] = failed ? 0xFF : GREEN_R;
        out->fg[1] = failed ? 0x60 : GREEN_G;
        out->fg[2] = failed ? 0x40 : GREEN_B;
    }
    MIX("T", 1);
    MIX(t.uri, strlen(t.uri));
    MIX(t.art, strlen(t.art));
    MIX(out->caption, strlen(out->caption));
    MIX(&out->has_image, 1);
    MIX(&playing, 1);
    MIX(&failed, 1);
    out->sig = h;
    return true;
}

static bool tl_vp_touch(int idx)
{
    bool linked = tl_active();   /* closes a list of another link */
    CACHE_LOCK();
    int ti = -1;
    spotify_key_role_t role = spotify_tl_key_role(idx, s_tl.n, &ti);
    bool accept = false;
    if (role == SPOTIFY_KEY_TRACK && linked && s_tl.active && !s_tl.loading && s_tl.drawn_seq[ti] == s_tl.seq) {
        /* bound to what is on screen: while a page is being fetched, or committed but not yet rendered on this key, the key
         * still shows the old page, and the press must not be applied to whatever the new page puts on it */
        s_tl.play_req = ti;
        strlcpy(s_tl.play_uri, s_tl.t[ti].uri, sizeof(s_tl.play_uri));
        accept = true;
    }
    CACHE_UNLOCK();
    if (role == SPOTIFY_KEY_BACK) {
        tl_close();
    } else if (accept) {
        wake_worker();
    }
    return true;   /* every key of the generated page is ours: the configured keys underneath do not fire */
}

static bool tl_vp_rotate(int delta)
{
    CACHE_LOCK();
    long v = (long)s_tl.pending_delta + delta;
    s_tl.pending_delta = v > 1000 ? 1000 : (v < -1000 ? -1000 : (int)v);
    CACHE_UNLOCK();
    wake_worker();
    return true;
}

static const svc_vpage_t TL_VPAGE = {
    .active = tl_vp_active, .key = tl_vp_key, .touch = tl_vp_touch, .rotate = tl_vp_rotate, .close = tl_close,
};

/* ---- key faces ---- */

/* Name and picture of a playlist / album (s_cache_lock held; valid until it is released), "" = not known (yet): the worker looks it up. */
static void list_info(const char *uri, const char **name, const char **art)
{
    *name = *art = "";
    for (int i = 0; i < s_npl; i++) {
        if (!strcmp(s_pl[i].uri, uri)) {
            *name = s_pl[i].name;
            *art = s_pl[i].art;
        }
    }
    const int64_t now = mono_ms();
    const bool fresh = now - s_pl_ms < SPOTIFY_COVER_FRESH_MS;   /* only a page with a playlist knob reads the list again */
    if ((*name)[0] && (*art)[0] && fresh) {
        return;
    }
    bool ask = false;
    const spotify_cover_t *c = s_covers ? spotify_cover_get(s_covers, SPOTIFY_COVERS_MAX, uri, now, ++s_covers_clock, &ask) : NULL;
    if (ask) {
        wake_worker();
    }
    if (c) {
        *name = (*name)[0] ? *name : c->name;
        *art = (*art)[0] && (fresh || !c->art[0]) ? *art : c->art;
    }
}

/* REQ-0053: a key that plays a playlist always shows the picture of it; until it is there, the key looks as configured. */
static bool playlist_face(const cJSON *action, uint16_t *img, svc_face_t *out)
{
    const cJSON *p = cJSON_GetObjectItem(action, "uri");
    char uri[SPOTIFY_URI_MAX], art[SVC_IMG_URL_MAX];
    if (!cJSON_IsString(p) || !spotify_normalize_uri(p->valuestring, SPOTIFY_T_CONTEXT, uri, sizeof(uri), NULL, 0)) {
        return false;
    }
    const char *known_name, *known_art;
    CACHE_LOCK();
    list_info(uri, &known_name, &known_art);
    strlcpy(art, known_art, sizeof(art));
    CACHE_UNLOCK();
    if (!art[0] || !svc_image_get(art, img)) {
        return false;
    }
    out->has_image = out->cover = true;
    uint32_t h = 2166136261u;
    MIX("P", 1);
    MIX(art, strlen(art));
    out->sig = h;
    return true;
}

/* REQ-0041, REQ-0042: is s_np recent enough to be shown as the state / volume of now? No after a while on a page that does not poll; the
 * next poll then redraws even if nothing changed. CACHE_LOCK held. */
static bool np_recent(void)
{
    if (!s_np_valid || s_np_gen != services_link_gen(&SPOTIFY)) {
        return false;
    }
    if (esp_timer_get_time() - s_np_read_us < (SPOTIFY_STATE_MAX_AGE_MS + SPOTIFY_POLL_MS) * 1000LL) {   /* + the poll that is on its way */
        return true;
    }
    s_np_shown_valid = false;
    return false;
}

static bool sp_key_face(const svc_service_t *s, const char *op, const cJSON *action, unsigned own, uint16_t *img, svc_face_t *out)
{
    spotify_np_t np;
    bool valid;
    CACHE_LOCK();
    np = np_pressed();
    valid = s_np_valid && s_np_gen == services_link_gen(&SPOTIFY);
    const bool recent = np_recent();
    CACHE_UNLOCK();
    uint32_t h = 2166136261u;
    if (!strcmp(op, "now_playing")) {
        const char *which = svc_param_str(action, "caption");
        spotify_np_caption(&np, valid, which, out->caption, sizeof(out->caption));
        out->playing = true;
        out->name = true;
        bool active = valid && np.active;
        if (active) {
            out->cover = true;
            out->has_image = np.art[0] && svc_image_get(np.art, img);   /* false: it has none, or it is not loaded (yet) */
        } else if (own & SVC_OWN_ICON) {
            return false;
        } else {
            out->icon = "music";   /* nothing playing */
        }
        MIX("N", 1);
        MIX(np.art, active ? strlen(np.art) : 0);
        MIX(out->caption, strlen(out->caption));
        MIX(&out->has_image, 1);
        MIX(&active, 1);
        out->sig = h;
        return true;
    }
    if (!strcmp(op, "play_playlist") && !(own & SVC_OWN_ICON) && playlist_face(action, img, out)) {
        return true;
    }
    spotify_icon_t ic;
    if (own || !spotify_op_icon(op, recent, &np, &ic)) {   /* an old state is not shown as the one of now (REQ-0042) */
        return false;   /* an explicit label / icon of the key always wins */
    }
    out->icon = ic.icon;
    out->state = ic.state;
    strlcpy(out->mark, ic.mark, sizeof(out->mark));
    if (ic.state > 0) {
        out->has_fg = true;
        out->fg[0] = GREEN_R;
        out->fg[1] = GREEN_G;
        out->fg[2] = GREEN_B;
    }
    MIX("I", 1);
    MIX(ic.icon, strlen(ic.icon));
    MIX(&ic.state, sizeof(ic.state));
    MIX(ic.mark, strlen(ic.mark));
    out->sig = h;
    return true;
}

/* REQ-0062: is it known that there is no player to control? No while the state is not known or too old. CACHE_LOCK held. */
static bool none_active(void)
{
    const bool recent = np_recent();
    if (recent && s_np_shown_valid && s_np_shown.active != s_np.active) {
        s_np_dropped = true;   /* an operation, not the poll, found that out: the next poll redraws even if it reads the same as the last one */
    }
    return recent && !s_np.active;
}

static bool no_device(void)
{
    CACHE_LOCK();
    const bool none = none_active();
    CACHE_UNLOCK();
    return none;
}

#define NO_DEVICE "No device"

static const char *sp_key_blocked(const svc_service_t *s, const char *op, const cJSON *action)
{
    (void)s;
    const char *uri = svc_param_str(action, "uri");
    return spotify_op_needs_device(op, uri && uri[0]) && no_device() ? NO_DEVICE : NULL;
}

static const char *sp_dial_blocked(const svc_service_t *s, const svc_mode_t *m, int failed)
{
    (void)s;
    if (failed && failed != ESP_ERR_NOT_FOUND) {
        return NULL;   /* for another reason */
    }
    return spotify_mode_needs_device(m->id, failed) && no_device() ? NO_DEVICE : NULL;
}

static int sp_key_state(const svc_service_t *s, const char *op, char *text, size_t cap)
{
    (void)s;
    CACHE_LOCK();
    const spotify_np_t np = np_pressed();
    const bool valid = np_recent();
    CACHE_UNLOCK();
    return spotify_op_state(op, valid, &np, text, cap);
}

/* ---- songs of a playlist for the "song" dial mode (REQ-0047) ---- */

#define SONGS_MAX_AGE_MS (5 * 60 * 1000)   /* read the list again for a new choice after this time */
static spotify_songs_t s_songs;               /* s_cache_lock; a loader also holds the io lock and checks that the list is still the same one */
static char s_songs_art[SVC_IMG_URL_MAX];     /* album cover (io lock) */
static int64_t s_songs_ms;                    /* when it was read */
#define SONGS_PAUSE_MAX_MS 300000   /* then a turn of the knob may ask again */
static int64_t s_songs_retry_ms;              /* after a failed request: no other one before this time */
static char s_applied_ctx[SPOTIFY_URI_MAX];   /* the list a dial started last, and when: Spotify reports the old one for a moment */
static int64_t s_applied_ms;
#define APPLIED_TRUST_MS 3000
#define SONGS_EMPTY_MSG "このプレイリストには、選べる曲がありません"

/* s_cache_lock held: forget the recorded candidate of a binding when it was shown under another link generation. */
static void cand_expire(int knob)
{
    if (knob >= 0 && knob < SVC_DIAL_KEYS && s_cand_gen[knob] != services_link_gen(&SPOTIFY)) {
        spotify_cand_set(s_cand, SVC_DIAL_KEYS, knob, NULL);
    }
}

#define SONG_WHOLE "whole"   /* recorded instead of a track URI while the list itself is the only candidate */

/* s_cache_lock held. The list the song dial `knob` chooses from: the playlist that another dial of the same page shows as its candidate, else
 * the one being played. false: none (or the player state is too old to tell). */
static bool song_target(int knob, char *ctx, char *name, size_t name_cap, bool *browsed)
{
    const uint32_t gen = services_link_gen(&SPOTIFY);
    const int first = knob - knob % 8;
    *browsed = false;
    name[0] = 0;
    for (int k = first; k < first + 8 && k < SVC_DIAL_KEYS; k++) {
        if (k == knob || !s_cand[k].valid || s_cand_gen[k] != gen ||
            !spotify_normalize_uri(s_cand[k].id, SPOTIFY_T_CONTEXT, ctx, SPOTIFY_URI_MAX, NULL, 0)) {
            continue;   /* a device id or a track is no list */
        }
        const char *known_name, *known_art;
        list_info(ctx, &known_name, &known_art);
        svc_utf8_copy(name, name_cap, known_name);
        *browsed = true;
        return true;
    }
    if (s_applied_ctx[0] && mono_ms() - s_applied_ms < APPLIED_TRUST_MS) {
        strlcpy(ctx, s_applied_ctx, SPOTIFY_URI_MAX);
        svc_utf8_copy(name, name_cap, s_applied);
        return true;
    }
    if (np_recent() && s_np.active && s_np.context_uri[0]) {
        strlcpy(ctx, s_np.context_uri, SPOTIFY_URI_MAX);
        return true;
    }
    return false;
}

/* A request for the songs failed (io lock held): the pause before the next one. Not for an account that was linked meanwhile. */
static void songs_failed(uint32_t gen)
{
    const int ra = __atomic_load_n(&s_ra429, __ATOMIC_ACQUIRE);
    CACHE_LOCK();
    if (gen == services_link_gen(&SPOTIFY)) {
        const int ms = spotify_retry_ms(ra == -2 ? 0 : ra > 0 ? ra : -1);
        s_songs_retry_ms = mono_ms() + (ms < SONGS_PAUSE_MAX_MS ? ms : SONGS_PAUSE_MAX_MS);
    }
    CACHE_UNLOCK();
}

/* Read the next page of s_songs (io lock held). */
static esp_err_t songs_load_page(void)
{
    char ctx[SPOTIFY_URI_MAX], id[32];
    CACHE_LOCK();
    strlcpy(ctx, s_songs.ctx, sizeof(ctx));
    const uint32_t gen = s_songs.gen;
    const int offset = s_songs.next_offset;
    s_songs.want = false;   /* a failure is not repeated until the next tick asks again */
    CACHE_UNLOCK();
    spotify_ctx_kind_t kind = spotify_context_kind(ctx, id, sizeof(id));
    int n = 0, total = -1;
    bool missing = kind == SPOTIFY_CTX_NONE;   /* an artist or a show: only as a whole */
    esp_err_t e = ESP_OK;
    if (!missing) {
        __atomic_store_n(&s_ra429, -2, __ATOMIC_RELEASE);
        e = fetch_tracks(kind, id, offset, SPOTIFY_SONGS_PAGE, s_songs_art, &n, &total, &missing);
        const int st = __atomic_load_n(&s_http_status, __ATOMIC_ACQUIRE);
        if (e != ESP_OK && kind == SPOTIFY_CTX_PLAYLIST && offset == 0 && (st == 403 || st == 404)) {
            missing = true;   /* the songs of some playlists are not given out (made by Spotify, private): it can still be played */
            svc_clear_error(&SPOTIFY);
            e = ESP_OK;
        }
    }
    if (e != ESP_OK) {
        songs_failed(gen);
        return e;
    }
    CACHE_LOCK();
    if (spotify_songs_match(&s_songs, ctx, services_link_gen(&SPOTIFY)) && s_songs.gen == gen) {
        if (missing && offset == 0) {
            s_songs.unavailable = true;
            s_songs.more = false;
        } else {
            spotify_songs_add(&s_songs, s_tl_tmp, n, SPOTIFY_SONGS_PAGE, total);
        }
    }
    CACHE_UNLOCK();
    return ESP_OK;
}

/* dial_prepare of the song mode. run: io lock held. */
static int songs_prepare(int knob, bool run)
{
    char ctx[SPOTIFY_URI_MAX] = "", name[SVC_NAME_MAX];
    bool browsed, has, known, empty;
    CACHE_LOCK();
    has = song_target(knob, ctx, name, sizeof(name), &browsed);
    known = has && s_songs.t && spotify_songs_match(&s_songs, ctx, services_link_gen(&SPOTIFY)) && mono_ms() - s_songs_ms <= SONGS_MAX_AGE_MS;
    empty = known && spotify_songs_count(&s_songs) == 0;   /* read a moment ago: nothing in it can be chosen */
    CACHE_UNLOCK();
    if (!run) {
        return !known || empty;
    }
    if (empty) {
        svc_set_error(&SPOTIFY, SONGS_EMPTY_MSG);
        return ESP_ERR_NOT_FOUND;   /* known without asking again */
    }
    const uint32_t gen = services_link_gen(&SPOTIFY);
    CACHE_LOCK();
    if (!s_songs.t) {
        s_songs.t = heap_caps_malloc(sizeof(*s_songs.t) * SPOTIFY_SONGS_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    const bool mem = s_songs.t != NULL, wait = mono_ms() < s_songs_retry_ms;
    spotify_songs_reset(&s_songs, "", "", gen);   /* a failure below leaves no list of something else behind */
    CACHE_UNLOCK();
    if (!mem) {
        svc_set_error(&SPOTIFY, "曲の一覧を読むためのメモリが足りません");
        return ESP_ERR_NO_MEM;
    }
    if (wait) {
        return ESP_FAIL;   /* the last request failed a moment ago (its reason is still shown in the Web UI) */
    }
    if (!has) {
        __atomic_store_n(&s_ra429, -2, __ATOMIC_RELEASE);
        esp_err_t e = fetch_state(NULL);
        if (e != ESP_OK) {
            songs_failed(gen);
            return e;
        }
        CACHE_LOCK();
        has = song_target(knob, ctx, name, sizeof(name), &browsed);
        CACHE_UNLOCK();
    }
    if (!has) {
        svc_set_error(&SPOTIFY, "再生中のプレイリスト / アルバムがありません。プレイリストを選ぶか、再生してから回してください");
        return ESP_ERR_NOT_FOUND;
    }
    CACHE_LOCK();
    spotify_songs_reset(&s_songs, ctx, name, gen);
    s_songs_ms = mono_ms();
    CACHE_UNLOCK();
    s_songs_art[0] = 0;
    for (int i = 0; i < 3; i++) {   /* a page may hold nothing that can be played (local files) */
        esp_err_t e = songs_load_page();
        CACHE_LOCK();
        const int n = spotify_songs_count(&s_songs);
        const bool more = s_songs.more;
        CACHE_UNLOCK();
        if (e != ESP_OK) {
            CACHE_LOCK();
            spotify_songs_reset(&s_songs, "", "", gen);
            CACHE_UNLOCK();
            return e;
        }
        if (n > 0) {
            return 0;
        }
        if (!more) {
            break;
        }
    }
    svc_set_error(&SPOTIFY, SONGS_EMPTY_MSG);
    return ESP_ERR_NOT_FOUND;
}

/* Worker: read on while somebody chooses near the end of what is loaded. */
static bool may_ask(void);

static void songs_work(void)
{
    CACHE_LOCK();
    const bool want = s_songs.want;
    CACHE_UNLOCK();
    if (want && !may_ask()) {
        CACHE_LOCK();
        s_songs.want = false;   /* asked for again when the knob gets there */
        CACHE_UNLOCK();
        return;
    }
    if (!want || svc_io_lock(&SPOTIFY, POLL_IO_WAIT_MS) != ESP_OK) {
        return;   /* busy: the worker comes back in a moment */
    }
    CACHE_LOCK();
    const bool still = s_songs.want && s_songs.gen == services_link_gen(&SPOTIFY);   /* may have been replaced while waiting */
    s_songs.want = false;
    CACHE_UNLOCK();
    if (still) {
        songs_load_page();
    }
    svc_io_unlock(&SPOTIFY);
}

/* Play the chosen song and go on with the rest of its list (io lock held). */
static int songs_apply(int knob, int idx)
{
    char ctx[SPOTIFY_URI_MAX] = "";
    spotify_track_t t;
    bool ok, whole;
    CACHE_LOCK();
    cand_expire(knob);
    whole = s_songs.unavailable;
    ok = knob >= 0 && knob < SVC_DIAL_KEYS && s_cand[knob].valid && idx >= 0 && idx < spotify_songs_count(&s_songs) &&
         s_songs.gen == services_link_gen(&SPOTIFY);
    memset(&t, 0, sizeof(t));
    if (ok) {
        strlcpy(ctx, s_songs.ctx, sizeof(ctx));
        if (!whole) {
            t = s_songs.t[idx];
        }
        ok = !strcmp(s_cand[knob].id, whole ? SONG_WHOLE : t.uri);   /* exactly what the side screen showed */
    }
    CACHE_UNLOCK();
    if (!ok) {
        svc_set_error(&SPOTIFY, "選択した候補を特定できません。もう一度選んでください");
        return SVC_DIAL_GONE;
    }
    esp_err_t e;
    if (whole) {
        e = play_uri(ctx, true);
    } else {
        char *body = spotify_body_play_offset(ctx, t.uri);
        e = body ? player(SVC_HTTP_PUT, "/play", body) : ESP_ERR_NO_MEM;
        free(body);
    }
    if (e == ESP_OK) {
        CACHE_LOCK();
        if (s_songs.name[0]) {
            strlcpy(s_applied, s_songs.name, sizeof(s_applied));
        } else if (strcmp(s_applied_ctx, ctx)) {
            s_applied[0] = 0;   /* the name of another list */
        }
        strlcpy(s_applied_ctx, ctx, sizeof(s_applied_ctx));
        s_applied_ms = mono_ms();
        spotify_cand_set(s_cand, SVC_DIAL_KEYS, knob, NULL);   /* after a failure it stays: a press tries it again */
        if (!whole && s_np_valid) {   /* show it at once; the poll that follows brings the real state */
            strlcpy(s_np.title, t.title, sizeof(s_np.title));
            strlcpy(s_np.artist, t.artist, sizeof(s_np.artist));
            strlcpy(s_np.track_uri, t.uri, sizeof(s_np.track_uri));
            strlcpy(s_np.context_uri, ctx, sizeof(s_np.context_uri));
            strlcpy(s_np.art, t.art, sizeof(s_np.art));
        } else {
            np_drop();
        }
        CACHE_UNLOCK();
        poll_kick();
    }
    return e == ESP_OK ? 0 : (int)e;
}

/* ---- the worker: now-playing poll + track list commands ---- */

/* Does anything on screen depend on the player state? A key of the active page with a state-dependent face, a dial that shows it, or
 * the track list page. Scanned every NEEDS_SCAN_MS (a few small config copies). */
static bool s_need_lists;      /* worker: a knob of the active page shows the playlists of the user */
static bool display_needs_state(void)
{
    if (tl_active()) {
        return true;
    }
    bool need = false;
    for (int i = 0; i <= CONFIG_MAX_KEY_INDEX && !need; i++) {
        cJSON *a = config_dup_key_action(-1, i);
        const cJSON *sv = cJSON_GetObjectItem(a, "service");
        const cJSON *op = cJSON_GetObjectItem(a, "op");
        need = cJSON_IsString(sv) && !strcmp(sv->valuestring, "spotify") && cJSON_IsString(op) && spotify_op_needs_state(op->valuestring);
        cJSON_Delete(a);
    }
    bool lists = false;
    for (int k = 1; k <= 6 && !(need && lists); k++) {
        cJSON *d = config_dup_knob_dial(-1, k);
        const cJSON *m;
        cJSON_ArrayForEach(m, cJSON_GetObjectItem(d, "modes")) {
            const cJSON *id = cJSON_GetObjectItem(m, "mode");
            need = need || cJSON_IsString(id);
            lists = lists || (cJSON_IsString(id) && !strcmp(id->valuestring, "playlist") && !cJSON_GetObjectItem(m, "uris"));
        }
        cJSON_Delete(d);
    }
    s_need_lists = lists;
    return need;
}

static bool np_changed(const spotify_np_t *a, const spotify_np_t *b)
{
    return a->active != b->active || a->is_playing != b->is_playing || a->shuffle != b->shuffle || strcmp(a->repeat, b->repeat) ||
           strcmp(a->title, b->title) || strcmp(a->artist, b->artist) || strcmp(a->art, b->art) || strcmp(a->track_uri, b->track_uri) ||
           strcmp(a->context_uri, b->context_uri) ||
           a->volume != b->volume;
}

/* REQ-0041, REQ-0042: the player cannot be asked any more, so what is on the screen may be wrong: show it as not known. The next answer
 * brings it back. */
static void state_lost(void)
{
    CACHE_LOCK();
    const bool shown = s_np_shown_valid || s_np_valid || s_np_dropped;   /* a dial or a script may have read it again */
    s_np_valid = false;
    s_np_shown_valid = s_np_dropped = false;
    CACHE_UNLOCK();
    if (shown) {
        ui_changed();
    }
}

static void poll_once(void)
{
    svc_status_t st;
    services_status(&SPOTIFY, &st);
    if (!services_network_ready()) {
        CACHE_LOCK();
        s_poll.idle = false;
        spotify_poll_done(&s_poll, mono_ms(), true, 0);   /* no IP yet: not a failure; spotify_network_ready() kicks the poll */
        CACHE_UNLOCK();
        state_lost();
        return;
    }
    if (!st.linked || !st.client_id_set) {
        CACHE_LOCK();
        s_poll.idle = false;
        spotify_poll_done(&s_poll, mono_ms(), true, 0);   /* nothing to ask: look again at the normal interval */
        CACHE_UNLOCK();
        return;
    }
    if (svc_io_lock(&SPOTIFY, POLL_IO_WAIT_MS) != ESP_OK) {
        poll_kick();   /* an operation is running: try again in a moment (not a failure) */
        CACHE_LOCK();
        const bool stale = s_np_valid && !np_recent();
        CACHE_UNLOCK();
        if (stale) {
            state_lost();
        }
        return;
    }
    spotify_np_t before, after;
    CACHE_LOCK();
    before = s_np_shown;   /* compared with what the screen was last told about, not with the shared fetch cache (Berry may refresh that) */
    bool had = s_np_shown_valid;
    const bool due = spotify_poll_due(&s_poll, mono_ms(), true);
    if (!due) {   /* an operation ended while this waited for it: Spotify still reports the old state, so ask when it said */
        CACHE_UNLOCK();
        svc_io_unlock(&SPOTIFY);
        return;
    }
    spotify_poll_begin(&s_poll);   /* a command kicked while this runs still gets its own poll */
    CACHE_UNLOCK();
    __atomic_store_n(&s_ra429, -2, __ATOMIC_RELEASE);
    esp_err_t e = fetch_state(&after);
    int ra = __atomic_load_n(&s_ra429, __ATOMIC_ACQUIRE);
    svc_io_unlock(&SPOTIFY);
    CACHE_LOCK();
    s_poll.idle = e == ESP_OK && !(after.active && after.is_playing);
    spotify_poll_done(&s_poll, mono_ms(), e == ESP_OK, ra == -2 ? 0 : (ra > 0 ? ra : 30));   /* 429 without a usable header: 30 s */
    /* a redraw since the last poll, also during the request, may have found no state, or an old one, and shown that nothing is known */
    had = had && s_np_shown_valid && !s_np_dropped;
    bool changed = e == ESP_OK && (!had || np_changed(&before, &after));
    if (changed) {
        s_np_shown = after;
        s_np_shown_valid = true;
        s_np_dropped = !s_np_valid;   /* dropped again since the answer */
    }
    const bool lost = spotify_poll_lost(&s_poll, mono_ms());
    CACHE_UNLOCK();
    if (changed) {
        ui_changed();
    } else if (lost) {
        state_lost();
    }
}

/* ---- pictures that are always shown (REQ-0053): the lists they come from are read again before the addresses expire ---- */

static int64_t s_lists_retry_ms;   /* worker only */

static bool may_ask(void)
{
    svc_status_t st;
    services_status(&SPOTIFY, &st);
    CACHE_LOCK();
    const bool paused = mono_ms() < s_back_off_ms;
    CACHE_UNLOCK();
    return st.linked && st.client_id_set && services_network_ready() && !paused;
}

/* The playlists of the user: a knob shows the first one before anything was chosen, also when the knob could not load them itself. */
static void lists_work(void)
{
    const int64_t now = mono_ms();
    CACHE_LOCK();
    const bool due = s_need_lists && now >= s_lists_retry_ms && (s_npl < 0 || now - s_pl_ms >= SPOTIFY_COVER_FRESH_MS) && !choosing();
    CACHE_UNLOCK();
    if (!due || !may_ask()) {
        return;
    }
    s_lists_retry_ms = now + 1000;
    if (svc_io_lock(&SPOTIFY, POLL_IO_WAIT_MS) != ESP_OK) {
        return;
    }
    const uint32_t gen = services_link_gen(&SPOTIFY);
    const esp_err_t e = fetch_playlists(true);
    svc_io_unlock(&SPOTIFY);
    s_lists_retry_ms = e == ESP_OK ? 0 : mono_ms() + LISTS_RETRY_MS;
    if (gen != services_link_gen(&SPOTIFY)) {
        CACHE_LOCK();
        s_npl = -1;   /* of another account */
        CACHE_UNLOCK();
    }
    if (e == ESP_OK) {
        ui_changed();
    }
}

/* One picture per call; true = more are waiting. */
#define COVER_GAP_MS 300   /* a page of new playlists must not be one burst of requests */
static bool covers_work(void)
{
    char uri[SPOTIFY_URI_MAX] = "", name[SVC_NAME_MAX], art[SVC_IMG_URL_MAX];
    CACHE_LOCK();
    const bool again = spotify_cover_expired(s_covers, SPOTIFY_COVERS_MAX, mono_ms());
    int i = spotify_cover_due(s_covers, SPOTIFY_COVERS_MAX);
    if (i >= 0) {
        strlcpy(uri, s_covers[i].uri, sizeof(uri));
    }
    CACHE_UNLOCK();
    if (again) {
        ui_changed();
    }
    if (i < 0 || !may_ask()) {
        return false;
    }
    if (svc_io_lock(&SPOTIFY, POLL_IO_WAIT_MS) != ESP_OK) {
        return true;
    }
    const uint32_t gen = services_link_gen(&SPOTIFY);
    const int retry = fetch_cover(uri, name, sizeof(name), art, sizeof(art));
    svc_io_unlock(&SPOTIFY);
    CACHE_LOCK();
    if (retry > 0 && mono_ms() + retry > s_back_off_ms) {
        s_back_off_ms = mono_ms() + retry;
    }
    const bool changed = gen == services_link_gen(&SPOTIFY) && spotify_cover_set(s_covers, SPOTIFY_COVERS_MAX, uri, name, art, mono_ms());
    if (retry > 0) {
        spotify_cover_put_off(s_covers, SPOTIFY_COVERS_MAX, uri, s_back_off_ms + 2 * (retry < SPOTIFY_POLL_MAX_MS ? retry : SPOTIFY_POLL_MAX_MS));
    }
    i = spotify_cover_due(s_covers, SPOTIFY_COVERS_MAX);
    CACHE_UNLOCK();
    if (changed) {
        ui_changed();
    }
    return i >= 0;
}

static bool linked_now(void)
{
    svc_status_t st;
    services_status(&SPOTIFY, &st);
    return st.linked && !st.unlink_pending;
}

/* The link changed (unlinked, re-linked, client id changed): drop everything shown or cached for the old account, close the track
 * list and ask for one redraw (nothing else would redraw an unlinked device). */
static void link_changed(void)
{
    uint32_t g = services_link_gen(&SPOTIFY);
    if (g == s_seen_link_gen) {
        return;
    }
    s_seen_link_gen = g;
    CACHE_LOCK();
    memset(&s_np, 0, sizeof(s_np));
    s_np.volume = -1;
    s_np_valid = false;
    memset(&s_np_shown, 0, sizeof(s_np_shown));
    s_np_shown_valid = false;
    s_npl = -1;
    s_ndev = -1;
    s_applied[0] = 0;
    s_applied_ctx[0] = 0;
    if (s_covers) {
        memset(s_covers, 0, sizeof(*s_covers) * SPOTIFY_COVERS_MAX);
    }
    s_lists_retry_ms = 0;
    s_back_off_ms = 0;
    spotify_poll_reset(&s_poll);
    s_songs_retry_ms = 0;
    spotify_songs_reset(&s_songs, "", "", g);
    for (int k = 0; k < SVC_DIAL_KEYS; k++) {
        spotify_cand_set(s_cand, SVC_DIAL_KEYS, k, NULL);
    }
    bool had_list = s_tl.active;
    CACHE_UNLOCK();
    svc_image_forget(linked_now());
    tl_close();   /* redraws when it was open */
    if (!had_list) {
        ui_changed();
    }
}

static void worker(void *arg)
{
    (void)arg;
    int64_t last_scan = -NEEDS_SCAN_MS;
    bool needed = false, dark = false;
    for (;;) {
        link_changed();
        const bool was_dark = dark;
        dark = no_device();
        if (was_dark && !dark) {   /* also when it is only not known any more, while the poll waits (429) */
            ui_changed();
        }
        int64_t now = mono_ms();
        if (now - last_scan >= NEEDS_SCAN_MS) {
            const bool was = needed;
            needed = display_needs_state();
            if (needed && !was) {
                CACHE_LOCK();
                spotify_poll_awake(&s_poll, mono_ms());
                CACHE_UNLOCK();
            }
            last_scan = mono_ms();
        }
        tl_work();
        songs_work();
        CACHE_LOCK();
        bool fail_over = s_tl.fail_idx >= 0 && mono_ms() >= s_tl.fail_until_ms;
        if (fail_over) {
            s_tl.fail_idx = -1;
        }
        bool due = spotify_poll_due(&s_poll, mono_ms(), needed);
        const bool lost = needed && spotify_poll_lost(&s_poll, mono_ms());
        CACHE_UNLOCK();
        if (fail_over || s_redraw_dirty) {
            s_redraw_dirty = false;
            ui_changed();
        }
        if (due) {
            poll_once();
        } else if (lost || !services_network_ready()) {   /* the next poll is far away, or would find no network */
            state_lost();
        }
        lists_work();
        const bool more = covers_work();
        CACHE_LOCK();
        int wait = spotify_poll_wait_ms(&s_poll, mono_ms(), needed);
        bool tl_wait = s_songs.want || (s_tl.active && (s_tl.fail_idx >= 0 || s_tl.pending_delta || s_tl.play_req >= 0));
        CACHE_UNLOCK();
        if (s_redraw_dirty) {
            wait = 100;
        }
        if (tl_wait && wait > 100) {
            wait = 100;
        }
        if (more && wait > COVER_GAP_MS) {
            wait = COVER_GAP_MS;
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait > 0 ? wait : 20));
    }
}

static int sp_exec(const svc_service_t *s, const char *op, const cJSON *p)
{
    int rc;
    if (!strcmp(op, "track_list_page")) {
        return (int)tl_open(p);
    }
    op = op_of_key(op);
    rc = exec_op(s, op, p);
    if (rc == 0) {
        optimistic(op);
    } else {
        if (no_device()) {
            ui_changed();   /* the reason, at once */
        }
        poll_kick();   /* perhaps the state was not what the keys showed */
    }
    return rc;
}

/* ---------------------------------------------------------------- dial hooks */

static bool is_mode(const svc_mode_t *m, const char *id)
{
    return !strcmp(m->id, id);
}

/* Fixed playlist list of the mode config, or NULL. */
static const cJSON *fixed_list(const cJSON *cfg)
{
    const cJSON *l = cJSON_GetObjectItem(cfg, "uris");
    return cJSON_IsArray(l) ? l : NULL;
}

static int fixed_norm(const cJSON *cfg, int idx, char *out, size_t cap)
{
    const cJSON *l = fixed_list(cfg);
    const cJSON *it = l ? cJSON_GetArrayItem(l, idx) : NULL;
    return cJSON_IsString(it) && spotify_normalize_uri(it->valuestring, SPOTIFY_T_CONTEXT, out, cap, NULL, 0) ? 0 : -1;
}

static int sp_dial_enter(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg)
{
    (void)s; (void)knob;
    esp_err_t e = ESP_OK;
    if (is_mode(m, "playlist")) {
        if (!fixed_list(cfg)) {   /* the names and pictures of a fixed list: fixed_want() */
            e = fetch_playlists(false);   /* refreshed every time the mode is entered */
        }
    } else if (is_mode(m, "device")) {
        e = fetch_devices();
    } else {
        spotify_np_t np;
        e = fetch_state(&np);   /* track / volume / seek */
    }
    return e == ESP_OK ? 0 : (int)e;
}

static int sp_dial_step(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg, int net)
{
    (void)s; (void)knob;
    esp_err_t e = ESP_OK;
    if (is_mode(m, "track")) {
        int n = net < 0 ? -net : net;
        for (int i = 0; i < n && i < TRACK_SKIP_MAX && e == ESP_OK; i++) {
            e = player(SVC_HTTP_POST, net > 0 ? "/next" : "/previous", NULL);
        }
        if (e == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(TRACK_REFETCH_DELAY_MS));   /* Spotify reports the old track for a moment after a skip */
            spotify_np_t np;
            fetch_state(&np);   /* new title; a failure here is not an error of the skip */
        }
    } else if (is_mode(m, "volume")) {
        int step = cfg_int(m, cfg, "step");
        int cur;
        e = current_volume(&cur);
        if (e == ESP_OK) {
            int next = spotify_volume_step(cur, net * step);
            e = next == cur ? ESP_OK : volume_put(next);
        }
    } else if (is_mode(m, "seek")) {
        int secs = cfg_int(m, cfg, "seconds");
        spotify_np_t np;
        e = fetch_state(&np);   /* fresh position: the user may have seeked elsewhere */
        if (e == ESP_OK && (!np.active || np.duration_ms < 0)) {
            err_noactive();
            e = ESP_ERR_NOT_FOUND;
        }
        if (e == ESP_OK) {
            int target = spotify_seek_target_ms(np.progress_ms, np.duration_ms, net * secs);
            char path[64];
            snprintf(path, sizeof(path), "/seek?position_ms=%d", target);
            e = player(SVC_HTTP_PUT, path, NULL);
            if (e == ESP_OK) {
                CACHE_LOCK();
                s_np.progress_ms = target;
                CACHE_UNLOCK();
            }
        }
    }
    if (e == ESP_OK) {
        poll_kick();   /* the state shown on a key / side screen changed (volume, position, track) */
    } else if (no_device()) {   /* the others show the reason, too, at once */
        ui_changed();
        poll_kick();
    }
    return e == ESP_OK ? 0 : (int)e;
}

static int sp_dial_count(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg)
{
    (void)s; (void)knob;
    int n = 0;
    if (is_mode(m, "playlist")) {
        const cJSON *l = fixed_list(cfg);
        if (l) {
            n = cJSON_GetArraySize(l);
            n = n > FIXED_MAX ? FIXED_MAX : n;
        } else {
            CACHE_LOCK();
            n = s_npl > 0 ? s_npl : 0;
            CACHE_UNLOCK();
        }
    } else if (is_mode(m, "device")) {
        CACHE_LOCK();
        n = s_ndev > 0 ? s_ndev : 0;
        CACHE_UNLOCK();
    } else if (is_mode(m, "song")) {
        CACHE_LOCK();
        n = s_songs.gen == services_link_gen(&SPOTIFY) ? spotify_songs_count(&s_songs) : 0;
        CACHE_UNLOCK();
    }
    return n;
}

static int sp_dial_current(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg)
{
    (void)s; (void)knob;
    int cur = -1;
    CACHE_LOCK();
    const bool np = s_np_valid && s_np.active;
    if (is_mode(m, "device")) {
        cur = spotify_active_device(s_dev, s_ndev > 0 ? s_ndev : 0);
    } else if (is_mode(m, "song") && np && !strcmp(s_songs.ctx, s_np.context_uri)) {
        cur = spotify_songs_find(&s_songs, s_np.track_uri);
    } else if (is_mode(m, "playlist") && np && s_np.context_uri[0] && !fixed_list(cfg)) {
        for (int i = 0; i < s_npl && cur < 0; i++) {
            cur = strcmp(s_pl[i].uri, s_np.context_uri) ? -1 : i;
        }
    }
    CACHE_UNLOCK();
    return cur;
}

static int sp_dial_prepare(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg, bool run)
{
    (void)s; (void)cfg;
    return is_mode(m, "song") ? songs_prepare(knob, run) : 0;
}

static int sp_dial_apply(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg, int idx)
{
    (void)s;
    esp_err_t e = ESP_ERR_INVALID_ARG;
    if (is_mode(m, "song")) {
        return songs_apply(knob, idx);
    }
    if (is_mode(m, "playlist")) {
        char uri[SPOTIFY_URI_MAX], name[SVC_NAME_MAX] = "";
        bool ok = false;
        if (fixed_list(cfg)) {
            ok = fixed_norm(cfg, idx, uri, sizeof(uri)) == 0;
            if (ok) {
                const char *known_name, *known_art;
                CACHE_LOCK();
                list_info(uri, &known_name, &known_art);
                strlcpy(name, known_name, sizeof(name));
                CACHE_UNLOCK();
            }
        } else {
            CACHE_LOCK();
            cand_expire(knob);   /* a candidate shown for another link is not applied (nor is the list it came from) */
            idx = spotify_cand_find_playlist(s_cand, SVC_DIAL_KEYS, knob, s_pl, s_npl > 0 ? s_npl : 0);   /* kept: a press after a failure tries it again */
            if (idx >= 0 && idx < s_npl) {
                strcpy(uri, s_pl[idx].uri);
                strlcpy(name, s_pl[idx].name, sizeof(name));
                ok = true;
            }
            CACHE_UNLOCK();
        }
        if (ok) {
            e = play_uri(uri, true);
            if (e == ESP_OK) {
                CACHE_LOCK();
                strlcpy(s_applied, name, sizeof(s_applied));
                strlcpy(s_applied_ctx, uri, sizeof(s_applied_ctx));
                s_applied_ms = mono_ms();
                np_drop();
                CACHE_UNLOCK();
            }
        } else {
            svc_set_error(&SPOTIFY, "選択した候補を特定できません。もう一度選んでください");   /* gone from the list, or no identity was recorded: no request */
            return SVC_DIAL_GONE;
        }
    } else if (is_mode(m, "device")) {
        spotify_device_t d = { 0 };
        bool ok = false;
        CACHE_LOCK();
        cand_expire(knob);
        idx = spotify_cand_find_device(s_cand, SVC_DIAL_KEYS, knob, s_dev, s_ndev > 0 ? s_ndev : 0);
        if (idx >= 0 && idx < s_ndev) {
            d = s_dev[idx];
            ok = true;
        }
        CACHE_UNLOCK();
        if (ok) {
            e = transfer_to(&d);
        } else {
            svc_set_error(&SPOTIFY, "選択した候補を特定できません。もう一度選んでください");   /* gone from the list, or no identity was recorded: no request */
            return SVC_DIAL_GONE;
        }
    }
    if (e == ESP_OK) {
        CACHE_LOCK();
        spotify_cand_set(s_cand, SVC_DIAL_KEYS, knob, NULL);
        CACHE_UNLOCK();
        poll_kick();
    }
    return e == ESP_OK ? 0 : (int)e;
}

static void view_name(svc_view_t *out, const char *name)
{
    svc_utf8_copy(out->text, sizeof(out->text), name);
    out->name = true;
}

static void view_art(svc_view_t *out, const char *url)
{
    out->art = true;
    strlcpy(out->art_url, url, sizeof(out->art_url));
}

/* A list on a side screen: its name (until it is known: that it is a playlist, and which one of the knob's list) and its picture. */
static void view_list(svc_view_t *out, const char *uri, int number, const char *else_name)
{
    const char *name, *art;
    list_info(uri, &name, &art);
    name = name[0] ? name : else_name;
    if (name[0]) {
        view_name(out, name);
    } else if (number > 0) {
        snprintf(out->text, sizeof(out->text), "List %d", number);
    } else {
        strlcpy(out->text, "Playlist", sizeof(out->text));
    }
    view_art(out, art);
}

/* Names and pictures of the whole fixed list of a dial are looked up as soon as the dial is shown (s_cache_lock held), so that they are there
 * when somebody turns it. true: uri (may be "") is one of them. */
static bool fixed_want(const cJSON *cfg, const char *uri)
{
    const cJSON *l = fixed_list(cfg);
    char norm[SPOTIFY_URI_MAX];
    bool in = false;
    for (int i = 0; l && i < cJSON_GetArraySize(l) && i < FIXED_MAX; i++) {
        if (fixed_norm(cfg, i, norm, sizeof(norm)) == 0) {
            const char *name, *art;
            list_info(norm, &name, &art);
            in = in || !strcmp(norm, uri);
        }
    }
    return in;
}

/* REQ-0050 (s_cache_lock held), see spotify_idle_list(). */
static void idle_playlist(const cJSON *cfg, svc_view_t *out)
{
    char first[SPOTIFY_URI_MAX] = "";
    const bool just_applied = s_applied_ctx[0] && mono_ms() - s_applied_ms < APPLIED_TRUST_MS;   /* Spotify still reports the old one */
    const char *playing = !just_applied && np_recent() && s_np.active ? s_np.context_uri : "";
    const bool listed = fixed_want(cfg, playing);
    if (fixed_list(cfg)) {
        if (fixed_norm(cfg, 0, first, sizeof(first)) != 0) {
            first[0] = 0;
        }
    } else if (s_npl > 0) {
        strlcpy(first, s_pl[0].uri, sizeof(first));
    }
    const char *uri = spotify_idle_list(playing, listed, s_applied_ctx, first);
    if (!uri[0]) {
        out->idle = "Playlist";   /* the list is not there (yet) */
        return;
    }
    view_list(out, uri, uri == first && fixed_list(cfg) ? 1 : 0, uri == s_applied_ctx ? s_applied : "");
}

static void sp_dial_view(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg, int cand, int pending,
                         svc_view_t *out)
{
    (void)s;
    memset(out, 0, sizeof(*out));
    bool read_on = false;
    CACHE_LOCK();
    spotify_cand_set(s_cand, SVC_DIAL_KEYS, knob, NULL);   /* set again below when a candidate of a shared list is shown */
    if (is_mode(m, "song") && cand >= 0) {
        if (s_songs.gen == services_link_gen(&SPOTIFY) && cand < spotify_songs_count(&s_songs)) {
            const bool whole = s_songs.unavailable;
            if (whole) {
                view_list(out, s_songs.ctx, 0, "");
                strlcpy(out->text, "No song list", sizeof(out->text));
                out->name = false;
            } else {
                view_name(out, s_songs.t[cand].title);
                view_art(out, s_songs.t[cand].art);
            }
            spotify_cand_set(s_cand, SVC_DIAL_KEYS, knob, whole ? SONG_WHOLE : s_songs.t[cand].uri);
            if (knob >= 0 && knob < SVC_DIAL_KEYS) {
                s_cand_gen[knob] = s_songs.gen;
            }
            read_on = spotify_songs_near_end(&s_songs, cand, mono_ms() < s_songs_retry_ms);
        } else {
            strlcpy(out->text, "--", sizeof(out->text));
        }
    } else if (is_mode(m, "track") || is_mode(m, "song")) {
        if (s_np_valid && s_np_gen == services_link_gen(&SPOTIFY) && s_np.active && s_np.title[0]) {
            char both[sizeof(s_np.title) + 3 + sizeof(s_np.artist)];   /* never cut here, but by view_name(): not inside a character */
            snprintf(both, sizeof(both), s_np.artist[0] ? "%s - %s" : "%s", s_np.title, s_np.artist);
            view_name(out, both);
            view_art(out, s_np.art);
            out->playing = true;
        } else {
            strlcpy(out->text, "--", sizeof(out->text));
        }
    } else if (is_mode(m, "volume")) {
        if (np_recent() && s_np.active && s_np.volume >= 0) {
            out->has_value = true;
            out->value = spotify_volume_step(s_np.volume, pending * cfg_int(m, cfg, "step"));
            out->vmin = 0;
            out->vmax = 100;
        } else {
            strlcpy(out->text, "--", sizeof(out->text));
        }
    } else if (is_mode(m, "seek")) {
        if (pending) {
            snprintf(out->text, sizeof(out->text), "%+ds", pending * cfg_int(m, cfg, "seconds"));
        } else if (s_np_valid && s_np.active && s_np.progress_ms >= 0) {
            char a[16], b[16];
            svc_format_time(a, sizeof(a), s_np.progress_ms / 1000);
            svc_format_time(b, sizeof(b), s_np.duration_ms >= 0 ? s_np.duration_ms / 1000 : 0);
            snprintf(out->text, sizeof(out->text), "%s/%s", a, b);
        } else {
            strlcpy(out->text, "--", sizeof(out->text));
        }
    } else if (is_mode(m, "playlist")) {
        const cJSON *l = fixed_list(cfg);
        if (cand >= 0 && l) {
            char norm[SPOTIFY_URI_MAX];
            const bool known = fixed_norm(cfg, cand, norm, sizeof(norm)) == 0;
            fixed_want(cfg, "");
            if (known) {
                view_list(out, norm, cand + 1, "");
            } else {
                strlcpy(out->text, "?", sizeof(out->text));
            }
            spotify_cand_set(s_cand, SVC_DIAL_KEYS, knob, known ? norm : NULL);   /* the song dial of this page chooses from it */
            if (knob >= 0 && knob < SVC_DIAL_KEYS) {
                s_cand_gen[knob] = services_link_gen(&SPOTIFY);
            }
        } else if (cand >= 0 && cand < s_npl) {
            view_name(out, s_pl[cand].name);
            view_art(out, s_pl[cand].art);
            spotify_cand_set(s_cand, SVC_DIAL_KEYS, knob, s_pl[cand].uri);
            if (knob >= 0 && knob < SVC_DIAL_KEYS) {
                s_cand_gen[knob] = services_link_gen(&SPOTIFY);
            }
        } else {
            idle_playlist(cfg, out);
        }
    } else if (is_mode(m, "device")) {
        if (cand >= 0 && cand < s_ndev) {
            view_name(out, s_dev[cand].name);
            spotify_cand_set(s_cand, SVC_DIAL_KEYS, knob, s_dev[cand].id);
            if (knob >= 0 && knob < SVC_DIAL_KEYS) {
                s_cand_gen[knob] = services_link_gen(&SPOTIFY);
            }
        } else if (s_np_valid && s_np.active && s_np.device[0]) {
            view_name(out, s_np.device);
        } else {
            const int a = spotify_active_device(s_dev, s_ndev > 0 ? s_ndev : 0);
            if (a >= 0) {
                view_name(out, s_dev[a].name);
            } else {
                out->idle = "Device";
            }
        }
    }
    CACHE_UNLOCK();
    if (read_on) {
        wake_worker();
    }
}

/* ---------------------------------------------------------------- registration */

static const svc_service_t SPOTIFY = {
    .id = "spotify",
    .name = "Spotify",
    .auth = SVC_AUTH_OAUTH_PKCE,
    .oauth = &SPOTIFY_OAUTH,
    .setup_help = "developer.spotify.com/dashboard でアプリを作成し (Web API を選択)、Redirect URI に "
                  SPOTIFY_REDIRECT_URI " を登録して、表示された Client ID を入力してください。再生の操作には Spotify Premium が必要です。",
    .ops = SPOTIFY_OPS,
    .nops = SPOTIFY_NOPS,
    .modes = SPOTIFY_MODES,
    .nmodes = SPOTIFY_NMODES,
    .exec = sp_exec,
    .queued = sp_queued,
    .dial_enter = sp_dial_enter,
    .dial_step = sp_dial_step,
    .dial_prepare = sp_dial_prepare,
    .dial_count = sp_dial_count,
    .dial_current = sp_dial_current,
    .dial_apply = sp_dial_apply,
    .dial_view = sp_dial_view,
    .key_face = sp_key_face,
    .key_state = sp_key_state,
    .key_blocked = sp_key_blocked,
    .dial_blocked = sp_dial_blocked,
    .vpage = &TL_VPAGE,
};

esp_err_t spotify_init(void)
{
    s_cache_lock = xSemaphoreCreateMutexStatic(&s_cache_lock_buf);
    s_np.volume = -1;
    s_tl.play_req = -1;
    s_tl.fail_idx = -1;
    s_tl.total = -1;
    return services_register(&SPOTIFY);
}

esp_err_t spotify_start(void)
{
    if (s_worker) {
        return ESP_ERR_INVALID_STATE;
    }
    /* The worker reads the config at once (display_needs_state): it may only exist after config_init() created its lock. */
    s_seen_link_gen = services_link_gen(&SPOTIFY);
    if (!linked_now()) {
        svc_image_forget(false);   /* the power may have failed right after the link was removed */
    }
    s_covers = heap_caps_calloc(SPOTIFY_COVERS_MAX, sizeof(*s_covers), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (xTaskCreate(worker, "sp_worker", WORKER_STACK, NULL, 3, &s_worker) != pdPASS) {
        s_worker = NULL;
        ESP_LOGW("spotify", "worker task: no memory (no now-playing poll, no track list paging)");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
