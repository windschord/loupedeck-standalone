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
#include "esp_timer.h"
#include "services.h"
#include "spotify.h"

#define API "https://api.spotify.com/v1"
#define PLAYER_URL API "/me/player"
#define VOL_CACHE_US (10 * 1000000LL)
#define IO_WAIT_SCRIPT_MS 10000
#define TRACK_SKIP_MAX 5          /* ticks of the "track" dial mode turned into next/previous per flush */
#define TRACK_REFETCH_DELAY_MS 500
#define FIXED_MAX 8
#define NAME_CACHE_MAX 16

static const svc_service_t SPOTIFY;   /* defined at the bottom */
static SemaphoreHandle_t s_cache_lock;
static StaticSemaphore_t s_cache_lock_buf;   /* static: spotify_init() cannot fail for lack of memory (registration is needed to validate saved configs) */
#define CACHE_LOCK()   xSemaphoreTake(s_cache_lock, portMAX_DELAY)
#define CACHE_UNLOCK() xSemaphoreGive(s_cache_lock)

/* ---- caches (s_cache_lock) ---- */
static spotify_np_t s_np;
static bool s_np_valid;
static int64_t s_np_us;
static uint32_t s_np_gen;                    /* services_link_gen() when s_np was read: a cache of an older link is never used */
static spotify_playlist_t *s_pl;             /* PSRAM, SPOTIFY_PLAYLISTS_MAX entries (allocated on the first fetch) */
static int s_npl = -1;                       /* -1 = not loaded */
static spotify_device_t s_dev[SPOTIFY_DEVICES_MAX];
static int s_ndev = -1;
static struct { char uri[SPOTIFY_URI_MAX]; char name[48]; } s_names[NAME_CACHE_MAX];   /* names of fixed playlists */
static int s_nnames;
static char s_applied[48];                   /* name of the playlist the dial applied last */
/* Identity (playlist URI / device id) of the candidate each knob last SHOWED from a shared list. The dial state machine only keeps
 * an index; the lists are shared between knobs and refreshed by every enter(), so the index alone could point to another item
 * when the candidate is finally applied. apply() resolves the shown identity again and refuses when it is gone. */
#define CAND_KNOBS 7
static struct { bool valid; char id[SPOTIFY_URI_MAX]; } s_cand[CAND_KNOBS];

void spotify_last_error(char *out, size_t len)
{
    svc_last_error(&SPOTIFY, out, len);
}

static void err_noactive(void)
{
    svc_set_error(&SPOTIFY, "再生中のデバイスがありません (Spotify アプリで一度再生してください: NO_ACTIVE_DEVICE)");
}

/* ---------------------------------------------------------------- HTTP helpers */

/* Map an HTTP status to a result (and a Japanese message). 2xx -> ESP_OK. */
static esp_err_t status_to_err(const svc_resp_t *r)
{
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
    esp_err_t e = svc_api_call(&SPOTIFY, m, url, body ? "application/json" : NULL, body, r);
    if (e != ESP_OK) {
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
    s_np_us = esp_timer_get_time();
    s_np_gen = gen;
    CACHE_UNLOCK();
    if (out) {
        *out = np;
    }
    return ESP_OK;
}

static void cache_volume(int v, uint32_t gen)
{
    CACHE_LOCK();
    s_np.volume = v;
    s_np_valid = true;
    s_np_us = esp_timer_get_time();   /* only after a PUT that succeeded: skipped (already at 0 / 100) steps never refresh it */
    s_np_gen = gen;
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
        s_np_valid = false;   /* unknown now: re-read next time */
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

/* Playlists are read in pages of SPOTIFY_PLAYLISTS_PAGE (a page of 50 can exceed the response buffer) and parsed one page at a
 * time, up to SPOTIFY_PLAYLISTS_MAX in total. The list lives in PSRAM. */
static esp_err_t fetch_playlists(void)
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
    if (!s_pl) {
        s_pl = heap_caps_malloc(sizeof(*s_pl) * SPOTIFY_PLAYLISTS_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_pl) {
        memcpy(s_pl, tmp, sizeof(tmp[0]) * (size_t)n);
        s_npl = n;
    }
    CACHE_UNLOCK();
    free(tmp);   /* heap_caps memory is released with free() as well */
    return s_pl ? ESP_OK : ESP_ERR_NO_MEM;
}

/* Name of a fixed playlist (cached); playlists get their real name, other kinds a generic one. */
static void resolve_fixed_name(const char *uri)
{
    CACHE_LOCK();
    for (int i = 0; i < s_nnames; i++) {
        if (!strcmp(s_names[i].uri, uri)) {
            CACHE_UNLOCK();
            return;
        }
    }
    CACHE_UNLOCK();
    char name[48] = "";
    char id[32];
    if (spotify_playlist_id(uri, id, sizeof(id))) {
        char url[160];
        snprintf(url, sizeof(url), API "/playlists/%s?fields=name", id);
        svc_resp_t r;
        if (call(SVC_HTTP_GET, url, NULL, &r) == ESP_OK) {
            spotify_parse_name(r.body, name, sizeof(name));
            svc_resp_free(&r);
        }
    }
    if (!name[0]) {
        const char *t = strchr(uri + 8, ':');
        snprintf(name, sizeof(name), "%.12s", t ? t + 1 : uri);
    }
    CACHE_LOCK();
    if (s_nnames < NAME_CACHE_MAX) {
        strlcpy(s_names[s_nnames].uri, uri, sizeof(s_names[0].uri));
        strlcpy(s_names[s_nnames].name, name, sizeof(s_names[0].name));
        s_nnames++;
    }
    CACHE_UNLOCK();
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
        s_np_valid = false;
        CACHE_UNLOCK();
    }
    return e;
}

static int sp_exec(const svc_service_t *s, const char *op, const cJSON *p)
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
        e = fetch_state(&np);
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
        e = fetch_state(&np);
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
        const cJSON *l = fixed_list(cfg);
        if (l) {
            char norm[SPOTIFY_URI_MAX];
            for (int i = 0; i < cJSON_GetArraySize(l) && i < FIXED_MAX; i++) {
                if (fixed_norm(cfg, i, norm, sizeof(norm)) == 0) {
                    resolve_fixed_name(norm);
                }
            }
        } else {
            e = fetch_playlists();   /* refreshed every time the mode is entered */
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
    }
    return n;
}

static int sp_dial_current(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg)
{
    (void)s; (void)knob; (void)cfg;
    int cur = -1;
    if (is_mode(m, "device")) {
        CACHE_LOCK();
        cur = spotify_active_device(s_dev, s_ndev > 0 ? s_ndev : 0);
        CACHE_UNLOCK();
    }
    return cur;
}

/* The index of the shown candidate in the current list (by identity), or -1 when it is not there any more. cache lock held. */
static int cand_resolve_locked(int knob, bool devices, int idx)
{
    if (knob < 1 || knob >= CAND_KNOBS || !s_cand[knob].valid) {
        return idx;   /* nothing recorded: the index is all there is */
    }
    int n = devices ? (s_ndev > 0 ? s_ndev : 0) : (s_npl > 0 ? s_npl : 0);
    for (int i = 0; i < n; i++) {
        if (!strcmp(devices ? s_dev[i].id : s_pl[i].uri, s_cand[knob].id)) {
            return i;
        }
    }
    return -1;
}

static int sp_dial_apply(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg, int idx)
{
    (void)s;
    esp_err_t e = ESP_ERR_INVALID_ARG;
    if (is_mode(m, "playlist")) {
        char uri[SPOTIFY_URI_MAX], name[48] = "";
        bool ok = false;
        if (fixed_list(cfg)) {
            ok = fixed_norm(cfg, idx, uri, sizeof(uri)) == 0;
            CACHE_LOCK();
            for (int i = 0; ok && i < s_nnames; i++) {
                if (!strcmp(s_names[i].uri, uri)) {
                    strlcpy(name, s_names[i].name, sizeof(name));
                }
            }
            CACHE_UNLOCK();
        } else {
            CACHE_LOCK();
            idx = cand_resolve_locked(knob, false, idx);
            if (knob >= 1 && knob < CAND_KNOBS) {
                s_cand[knob].valid = false;
            }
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
                s_np_valid = false;
                CACHE_UNLOCK();
            }
        } else {
            svc_set_error(&SPOTIFY, "選択した候補が一覧から消えました。もう一度選んでください");
            e = ESP_ERR_NOT_FOUND;
        }
    } else if (is_mode(m, "device")) {
        spotify_device_t d = { 0 };
        bool ok = false;
        CACHE_LOCK();
        idx = cand_resolve_locked(knob, true, idx);
        if (knob >= 1 && knob < CAND_KNOBS) {
            s_cand[knob].valid = false;
        }
        if (idx >= 0 && idx < s_ndev) {
            d = s_dev[idx];
            ok = true;
        }
        CACHE_UNLOCK();
        if (ok) {
            e = transfer_to(&d);
        } else {
            svc_set_error(&SPOTIFY, "選択した候補が一覧から消えました。もう一度選んでください");
            e = ESP_ERR_NOT_FOUND;
        }
    }
    return e == ESP_OK ? 0 : (int)e;
}

static void sp_dial_view(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg, int cand, int pending,
                         svc_view_t *out)
{
    (void)s;
    memset(out, 0, sizeof(*out));
    CACHE_LOCK();
    if (knob >= 1 && knob < CAND_KNOBS) {
        s_cand[knob].valid = false;   /* set again below when a candidate of a shared list is shown */
    }
    if (is_mode(m, "track")) {
        svc_utf8_copy(out->text, sizeof(out->text), s_np_valid && s_np.active && s_np.title[0] ? s_np.title : "--");
    } else if (is_mode(m, "volume")) {
        if (s_np_valid && s_np.active && s_np.volume >= 0) {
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
            const char *nm = NULL;
            if (fixed_norm(cfg, cand, norm, sizeof(norm)) == 0) {
                for (int i = 0; i < s_nnames; i++) {
                    if (!strcmp(s_names[i].uri, norm)) {
                        nm = s_names[i].name;
                    }
                }
            }
            svc_utf8_copy(out->text, sizeof(out->text), nm ? nm : "?");
        } else if (cand >= 0 && cand < s_npl) {
            svc_utf8_copy(out->text, sizeof(out->text), s_pl[cand].name);
            if (knob >= 1 && knob < CAND_KNOBS) {
                s_cand[knob].valid = true;
                strlcpy(s_cand[knob].id, s_pl[cand].uri, sizeof(s_cand[knob].id));
            }
        } else if (s_applied[0]) {
            svc_utf8_copy(out->text, sizeof(out->text), s_applied);
        } else {
            strlcpy(out->text, "Turn knob", sizeof(out->text));
        }
    } else if (is_mode(m, "device")) {
        if (cand >= 0 && cand < s_ndev) {
            svc_utf8_copy(out->text, sizeof(out->text), s_dev[cand].name);
            if (knob >= 1 && knob < CAND_KNOBS) {
                s_cand[knob].valid = true;
                strlcpy(s_cand[knob].id, s_dev[cand].id, sizeof(s_cand[knob].id));
            }
        } else if (s_np_valid && s_np.active && s_np.device[0]) {
            svc_utf8_copy(out->text, sizeof(out->text), s_np.device);
        } else {
            int a = spotify_active_device(s_dev, s_ndev > 0 ? s_ndev : 0);
            svc_utf8_copy(out->text, sizeof(out->text), a >= 0 ? s_dev[a].name : "Turn knob");
        }
    }
    CACHE_UNLOCK();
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
    .dial_enter = sp_dial_enter,
    .dial_step = sp_dial_step,
    .dial_count = sp_dial_count,
    .dial_current = sp_dial_current,
    .dial_apply = sp_dial_apply,
    .dial_view = sp_dial_view,
};

esp_err_t spotify_init(void)
{
    s_cache_lock = xSemaphoreCreateMutexStatic(&s_cache_lock_buf);
    s_np.volume = -1;
    return services_register(&SPOTIFY);
}
