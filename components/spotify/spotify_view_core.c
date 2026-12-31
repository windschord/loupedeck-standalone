#include "spotify_view_core.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- key icons */

bool spotify_op_needs_state(const char *op)
{
    return op && (!strcmp(op, "play_pause") || !strcmp(op, "shuffle") || !strcmp(op, "repeat") || !strcmp(op, "now_playing"));
}

bool spotify_op_icon(const char *op, bool np_valid, const spotify_np_t *np, spotify_icon_t *out)
{
    if (!op || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    bool known = np_valid && np && np->active;
    if (!strcmp(op, "play_pause")) {
        out->symbol = known && np->is_playing ? SVC_SYM_PAUSE : SVC_SYM_PLAY;
    } else if (!strcmp(op, "play")) {
        out->symbol = SVC_SYM_PLAY;
    } else if (!strcmp(op, "pause")) {
        out->symbol = SVC_SYM_PAUSE;
    } else if (!strcmp(op, "next")) {
        out->symbol = SVC_SYM_NEXT;
    } else if (!strcmp(op, "prev")) {
        out->symbol = SVC_SYM_PREV;
    } else if (!strcmp(op, "shuffle")) {
        out->symbol = SVC_SYM_SHUFFLE;
        out->state = !known ? SPOTIFY_ICON_PLAIN : (np->shuffle ? SPOTIFY_ICON_ON : SPOTIFY_ICON_DIM);
    } else if (!strcmp(op, "repeat")) {
        out->symbol = SVC_SYM_LOOP;
        if (known) {
            bool off = !strcmp(np->repeat, "off");
            out->state = off ? SPOTIFY_ICON_DIM : SPOTIFY_ICON_ON;
            if (!strcmp(np->repeat, "track")) {
                strcpy(out->caption, "1");
            }
        }
    } else if (!strcmp(op, "volume_up")) {
        out->symbol = SVC_SYM_VOLUME_MAX;
    } else if (!strcmp(op, "volume_down") || !strcmp(op, "volume_set")) {
        out->symbol = SVC_SYM_VOLUME_MID;
    } else if (!strcmp(op, "play_track")) {
        out->symbol = SVC_SYM_AUDIO;
    } else if (!strcmp(op, "play_playlist") || !strcmp(op, "track_list_page")) {
        out->symbol = SVC_SYM_LIST;
    } else if (!strcmp(op, "transfer_device")) {
        out->symbol = SVC_SYM_WIFI;
    } else {
        return false;
    }
    return true;
}

/* REQ-0042 */
int spotify_op_state(const char *op, bool np_valid, const spotify_np_t *np, char *text, size_t cap)
{
    const char *t = "";
    int on = -1;
    if (op && np_valid && np && np->active) {
        if (!strcmp(op, "play_pause")) {
            on = np->is_playing;
            t = on ? "Playing" : "Paused";
        } else if (!strcmp(op, "shuffle")) {
            on = np->shuffle;
            t = on ? "On" : "Off";
        } else if (!strcmp(op, "repeat")) {
            on = strcmp(np->repeat, "off") != 0;
            t = !on ? "Off" : !strcmp(np->repeat, "track") ? "One" : "All";
        }
    }
    snprintf(text, cap, "%s", t);
    return on;
}

bool spotify_op_expect(const char *op, spotify_np_t *np)
{
    if (!op || !np->active) {
        return false;
    }
    if (!strcmp(op, "play")) {
        np->is_playing = true;
    } else if (!strcmp(op, "pause")) {
        np->is_playing = false;
    } else if (!strcmp(op, "play_pause")) {
        np->is_playing = !np->is_playing;
    } else if (!strcmp(op, "shuffle")) {
        np->shuffle = !np->shuffle;
    } else if (!strcmp(op, "repeat")) {
        snprintf(np->repeat, sizeof(np->repeat), "%s", spotify_repeat_next(np->repeat));
    } else {
        return false;
    }
    return true;
}

bool spotify_asked(spotify_asked_t *q, const char *op, bool on)
{
    spotify_np_t np = { .active = true };
    if (!spotify_op_expect(op, &np)) {
        return false;
    }
    if (on) {
        if (q->n >= SPOTIFY_ASKED_MAX) {
            return false;
        }
        snprintf(q->a[q->n].op, sizeof(q->a[0].op), "%s", op);
        q->a[q->n++].done = false;
        return true;
    }
    for (int i = 0; i < q->n; i++) {
        if (!strcmp(q->a[i].op, op)) {
            q->n--;
            memmove(&q->a[i], &q->a[i + 1], sizeof(q->a[0]) * (size_t)(q->n - i));
            return true;
        }
    }
    return false;
}

void spotify_asked_done(spotify_asked_t *q, const char *op)
{
    for (int i = 0; i < q->n; i++) {
        if (!q->a[i].done && !strcmp(q->a[i].op, op)) {
            q->a[i].done = true;
            return;
        }
    }
}

void spotify_asked_apply(const spotify_asked_t *q, spotify_np_t *np)
{
    for (int i = 0; i < q->n; i++) {
        if (!q->a[i].done) {
            spotify_op_expect(q->a[i].op, np);
        }
    }
}

void spotify_np_caption(const spotify_np_t *np, bool np_valid, const char *which, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return;
    }
    out[0] = 0;
    if (!np || !np_valid || !np->active || !which) {
        return;
    }
    if (!strcmp(which, "title")) {
        svc_utf8_copy(out, cap, np->title);
    } else if (!strcmp(which, "artist")) {
        svc_utf8_copy(out, cap, np->artist);
    }
}

/* ---------------------------------------------------------------- track list page */

spotify_key_role_t spotify_tl_key_role(int key, int n_on_page, int *track_idx)
{
    if (key == SPOTIFY_TL_BACK_KEY) {
        return SPOTIFY_KEY_BACK;
    }
    if (key >= 0 && key < SPOTIFY_TL_PER_PAGE && key < n_on_page) {
        if (track_idx) {
            *track_idx = key;
        }
        return SPOTIFY_KEY_TRACK;
    }
    return SPOTIFY_KEY_BLANK;
}

int spotify_tl_pages(int total)
{
    if (total <= 0) {
        return 1;
    }
    return (total + SPOTIFY_TL_PER_PAGE - 1) / SPOTIFY_TL_PER_PAGE;
}

int spotify_tl_wrap(int page, int delta, int pages)
{
    if (pages <= 1) {
        return 0;
    }
    long p = ((long)page + delta) % pages;
    if (p < 0) {
        p += pages;
    }
    return (int)p;
}

int spotify_tl_offset(int page)
{
    return page < 0 ? 0 : page * SPOTIFY_TL_PER_PAGE;
}

void spotify_tl_page_text(int page, int pages, char *out, size_t cap)
{
    if (out && cap) {
        snprintf(out, cap, "%d/%d", page + 1, pages < 1 ? 1 : pages);
    }
}

spotify_ctx_kind_t spotify_context_kind(const char *uri, char *id, size_t cap)
{
    if (!uri || !id || cap == 0) {
        return SPOTIFY_CTX_NONE;
    }
    id[0] = 0;
    spotify_ctx_kind_t kind = SPOTIFY_CTX_NONE;
    const char *p = NULL;
    if (!strncmp(uri, "spotify:playlist:", 17)) {
        kind = SPOTIFY_CTX_PLAYLIST;
        p = uri + 17;
    } else if (!strncmp(uri, "spotify:album:", 14)) {
        kind = SPOTIFY_CTX_ALBUM;
        p = uri + 14;
    }
    if (!p || strlen(p) != 22 || strlen(p) >= cap) {
        return SPOTIFY_CTX_NONE;
    }
    strcpy(id, p);
    return kind;
}

bool spotify_tracks_url(spotify_ctx_kind_t kind, const char *id, int offset, int limit, int variant, char *out, size_t cap)
{
    if (!id || !out || !cap || offset < 0 || limit < 1 || limit > 50) {
        return false;
    }
    int n;
    if (kind == SPOTIFY_CTX_PLAYLIST) {
        const char *seg = variant ? "items" : "tracks";
        const char *key = variant ? "item" : "track";
        n = snprintf(out, cap, "https://api.spotify.com/v1/playlists/%s/%s?limit=%d&offset=%d&fields=total,items(%s(uri,name,artists(name),album(images(url,width))))",
                     id, seg, limit, offset, key);
    } else if (kind == SPOTIFY_CTX_ALBUM) {
        n = snprintf(out, cap, "https://api.spotify.com/v1/albums/%s/tracks?limit=%d&offset=%d", id, limit, offset);
    } else {
        return false;
    }
    return n > 0 && (size_t)n < cap;
}

bool spotify_album_art_url(const char *id, char *out, size_t cap)
{
    if (!id || !out || !cap) {
        return false;
    }
    int n = snprintf(out, cap, "https://api.spotify.com/v1/albums/%s?fields=images(url,width)", id);
    return n > 0 && (size_t)n < cap;
}

static const char *str_of(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static void join_artists(const cJSON *artists, char *out, size_t cap)
{
    out[0] = 0;
    const cJSON *ar;
    cJSON_ArrayForEach(ar, artists) {
        const char *an = str_of(ar, "name");
        if (!an || !an[0]) {
            continue;
        }
        size_t l = strlen(out);
        if (l && l + 3 < cap) {
            memcpy(out + l, ", ", 3);
            l += 2;
        } else if (l) {
            break;   /* no room for a separator and a further name */
        }
        size_t before = l;
        svc_utf8_copy(out + l, cap - l, an);
        if (strlen(out) == before && before) {
            out[before - 2] = 0;   /* not even one character fitted: drop the separator again */
            break;
        }
    }
}

int spotify_parse_tracklist(const char *json, bool album, spotify_track_t *out, int max, int *total)
{
    if (total) {
        *total = -1;
    }
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return -1;
    }
    const cJSON *tj = cJSON_GetObjectItem(root, "total");
    if (total && cJSON_IsNumber(tj) && tj->valuedouble >= 0 && tj->valuedouble < 1e7) {
        *total = (int)tj->valuedouble;
    }
    int n = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(root, "items")) {
        if (n >= max) {
            break;
        }
        const cJSON *tr = it;
        if (!album) {
            tr = cJSON_GetObjectItem(it, "track");
            if (!cJSON_IsObject(tr)) {
                tr = cJSON_GetObjectItem(it, "item");
            }
        }
        const char *uri = cJSON_IsObject(tr) ? str_of(tr, "uri") : NULL;
        if (!uri) {
            continue;   /* removed track (null) */
        }
        spotify_track_t *t = &out[n];
        memset(t, 0, sizeof(*t));
        if (!spotify_normalize_uri(uri, SPOTIFY_T_PLAYABLE, t->uri, sizeof(t->uri), NULL, 0)) {
            continue;   /* local file or something else the API cannot play by URI */
        }
        const char *nm = str_of(tr, "name");
        svc_utf8_copy(t->title, sizeof(t->title), nm && nm[0] ? nm : "?");
        join_artists(cJSON_GetObjectItem(tr, "artists"), t->artist, sizeof(t->artist));
        if (!t->artist[0]) {
            const char *sn = str_of(cJSON_GetObjectItem(tr, "show"), "name");
            if (sn) {
                svc_utf8_copy(t->artist, sizeof(t->artist), sn);
            }
        }
        const cJSON *imgs = cJSON_GetObjectItem(cJSON_GetObjectItem(tr, "album"), "images");
        if (!cJSON_IsArray(imgs)) {
            imgs = cJSON_GetObjectItem(tr, "images");
        }
        spotify_pick_image(imgs, SPOTIFY_ART_MIN_PX, t->art, sizeof(t->art));
        n++;
    }
    cJSON_Delete(root);
    return n;
}

bool spotify_parse_album_art(const char *json, char *url, size_t cap)
{
    if (!url || !cap) {
        return false;
    }
    url[0] = 0;
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    bool ok = cJSON_IsObject(root) && spotify_pick_image(cJSON_GetObjectItem(root, "images"), SPOTIFY_ART_MIN_PX, url, cap);
    cJSON_Delete(root);
    return ok;
}

bool spotify_oembed_url(const char *uri, char *out, size_t cap)
{
    if (!uri || !out || cap == 0 || strncmp(uri, "spotify:", 8) != 0) {
        return false;
    }
    const char *type = uri + 8, *id = strchr(type, ':');
    if (!id || id == type || !id[1]) {
        return false;
    }
    for (const char *p = type; *p; p++) {   /* a normalised URI: nothing in it needs escaping */
        if (p != id && !isalnum((unsigned char)*p)) {
            return false;
        }
    }
    int n = snprintf(out, cap, "https://open.spotify.com/oembed?url=https%%3A%%2F%%2Fopen.spotify.com%%2F%.*s%%2F%s", (int)(id - type), type, id + 1);
    return n > 0 && (size_t)n < cap;
}

bool spotify_parse_oembed(const char *json, char *name, size_t name_cap, char *art, size_t art_cap)
{
    if (!name || !name_cap || !art || !art_cap) {
        return false;
    }
    name[0] = art[0] = 0;
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    const cJSON *t = cJSON_GetObjectItem(root, "title"), *u = cJSON_GetObjectItem(root, "thumbnail_url");
    if (cJSON_IsString(t)) {
        svc_utf8_copy(name, name_cap, t->valuestring);
    }
    if (cJSON_IsString(u) && svc_img_url_ok(u->valuestring) && strlen(u->valuestring) < art_cap) {
        strcpy(art, u->valuestring);
    }
    cJSON_Delete(root);
    return art[0] != 0;
}

const spotify_cover_t *spotify_cover_get(spotify_cover_t *c, int n, const char *uri, int64_t now_ms, uint32_t clock, bool *ask)
{
    if (!c || n <= 0 || !uri || !uri[0] || strlen(uri) >= sizeof(c[0].uri)) {
        return NULL;
    }
    int at = -1, old = 0;
    for (int i = 0; i < n && at < 0; i++) {
        if (!strcmp(c[i].uri, uri)) {
            at = i;
        } else if (!c[i].uri[0] ? c[old].uri[0] != 0 : c[old].uri[0] && (int32_t)(c[i].used - c[old].used) < 0) {
            old = i;
        }
    }
    if (at < 0) {
        at = old;
        memset(&c[at], 0, sizeof(c[at]));
        strcpy(c[at].uri, uri);
        c[at].next_ms = now_ms;
    }
    c[at].used = clock;
    if (now_ms >= c[at].next_ms) {
        c[at].want = true;
    }
    if (ask && c[at].want) {
        *ask = true;
    }
    return &c[at];
}

int spotify_cover_due(const spotify_cover_t *c, int n)
{
    for (int i = 0; c && i < n; i++) {
        if (c[i].uri[0] && c[i].want) {
            return i;
        }
    }
    return -1;
}

bool spotify_cover_expired(spotify_cover_t *c, int n, int64_t now_ms)
{
    bool any = false;
    for (int i = 0; c && i < n; i++) {
        if (c[i].uri[0] && !c[i].want && !c[i].told && now_ms >= c[i].next_ms) {
            c[i].told = any = true;
        }
    }
    return any;
}

bool spotify_cover_set(spotify_cover_t *c, int n, const char *uri, const char *name, const char *art, int64_t now_ms)
{
    for (int i = 0; c && uri && uri[0] && i < n; i++) {
        if (strcmp(c[i].uri, uri)) {
            continue;
        }
        bool changed = false;
        const bool have = art && art[0] && strlen(art) < sizeof(c[i].art);
        c[i].want = c[i].told = false;
        c[i].next_ms = now_ms + (have ? SPOTIFY_COVER_FRESH_MS : SPOTIFY_COVER_RETRY_MS);
        if (have && strcmp(c[i].art, art)) {
            strcpy(c[i].art, art);
            changed = true;
        }
        if (name && name[0] && strlen(name) < sizeof(c[i].name) && strcmp(c[i].name, name)) {
            strcpy(c[i].name, name);
            changed = true;
        }
        return changed;
    }
    return false;
}

void spotify_cover_put_off(spotify_cover_t *c, int n, const char *uri, int64_t next_ms)
{
    for (int i = 0; c && uri && uri[0] && i < n; i++) {
        if (!strcmp(c[i].uri, uri)) {
            c[i].want = c[i].told = false;
            c[i].next_ms = next_ms;
        }
    }
}

const char *spotify_idle_list(const char *playing, bool listed, const char *chosen, const char *first)
{
    char id[32];
    if (playing && playing[0] && (listed || spotify_playlist_id(playing, id, sizeof(id)))) {
        return playing;
    }
    return chosen && chosen[0] ? chosen : first ? first : "";
}

char *spotify_body_play_offset(const char *context_uri, const char *track_uri)
{
    if (!context_uri || !track_uri) {
        return NULL;
    }
    cJSON *o = cJSON_CreateObject();
    cJSON *off = cJSON_CreateObject();
    char *t = NULL;
    if (o && off && cJSON_AddStringToObject(o, "context_uri", context_uri) && cJSON_AddStringToObject(off, "uri", track_uri)) {
        if (cJSON_AddItemToObject(o, "offset", off)) {   /* only then is `off` owned by o */
            off = NULL;
            t = cJSON_PrintUnformatted(o);
        }
    }
    cJSON_Delete(off);
    cJSON_Delete(o);
    return t;
}

/* ---------------------------------------------------------------- songs of a playlist (REQ-0047) */

void spotify_songs_reset(spotify_songs_t *l, const char *ctx, const char *name, uint32_t gen)
{
    spotify_track_t *t = l->t;
    memset(l, 0, sizeof(*l));
    l->t = t;
    l->gen = gen;
    l->more = true;
    svc_utf8_copy(l->ctx, sizeof(l->ctx), ctx ? ctx : "");
    svc_utf8_copy(l->name, sizeof(l->name), name ? name : "");
}

void spotify_songs_add(spotify_songs_t *l, const spotify_track_t *page, int n, int limit, int total)
{
    for (int i = 0; l->t && i < n && l->n < SPOTIFY_SONGS_MAX; i++) {
        l->t[l->n++] = page[i];
    }
    l->next_offset += limit;
    l->more = l->n < SPOTIFY_SONGS_MAX && (total >= 0 ? l->next_offset < total : n > 0);
    l->want = false;
}

int spotify_songs_count(const spotify_songs_t *l)
{
    return l->unavailable ? 1 : l->n;
}

bool spotify_songs_match(const spotify_songs_t *l, const char *ctx, uint32_t gen)
{
    return ctx && ctx[0] && l->gen == gen && !strcmp(l->ctx, ctx);
}

int spotify_songs_find(const spotify_songs_t *l, const char *track_uri)
{
    for (int i = 0; track_uri && track_uri[0] && i < l->n; i++) {
        if (!strcmp(l->t[i].uri, track_uri)) {
            return i;
        }
    }
    return -1;
}

bool spotify_songs_near_end(spotify_songs_t *l, int idx, bool blocked)
{
    l->want = !blocked && l->more && !l->unavailable && idx >= l->n - SPOTIFY_SONGS_AHEAD;
    return l->want;
}

int spotify_retry_ms(int retry_after_s)
{
    int s = retry_after_s < 0 ? 30 : retry_after_s < 3 ? 3 : retry_after_s;
    return (s > SPOTIFY_RETRY_AFTER_MAX_S ? SPOTIFY_RETRY_AFTER_MAX_S : s) * 1000;
}

bool spotify_songs_missing(const char *json)
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    bool missing = cJSON_IsObject(root) && !cJSON_IsArray(cJSON_GetObjectItem(root, "items"));
    cJSON_Delete(root);
    return missing;
}

/* ---------------------------------------------------------------- poll schedule */

static int64_t interval_ms(const spotify_poll_t *p)
{
    if (p->idle && !p->fails && p->last_ms >= p->awake_until_ms) {
        return SPOTIFY_POLL_IDLE_MS;
    }
    int64_t iv = SPOTIFY_POLL_MS;
    for (int i = 0; i < p->fails && iv < SPOTIFY_POLL_MAX_MS; i++) {
        iv *= 2;
    }
    return iv > SPOTIFY_POLL_MAX_MS ? SPOTIFY_POLL_MAX_MS : iv;
}

/* When the next poll is due, if there were no pause. */
static int64_t planned(const spotify_poll_t *p, int64_t now)
{
    if (p->force_ms) {
        return p->force_ms;
    }
    return p->last_ms == 0 ? now : p->last_ms + interval_ms(p);
}

/* Milliseconds until the next poll may start (<= 0: now), ignoring "needed". */
static int64_t until_due(const spotify_poll_t *p, int64_t now)
{
    int64_t at = planned(p, now);
    if (p->backoff_until_ms && at < p->backoff_until_ms) {
        at = p->backoff_until_ms;
    }
    return at - now;
}

bool spotify_poll_due(const spotify_poll_t *p, int64_t now_ms, bool needed)
{
    return p && needed && until_due(p, now_ms) <= 0;
}

bool spotify_poll_lost(const spotify_poll_t *p, int64_t now_ms)
{
    if (!p || (!p->fails && p->backoff_until_ms <= planned(p, now_ms))) {   /* neither a failure nor a pause that delays the next poll */
        return false;
    }
    const int64_t wait = until_due(p, now_ms);
    return now_ms + (wait > 0 ? wait : 0) - p->ok_ms >= SPOTIFY_STATE_MAX_AGE_MS;
}

void spotify_poll_done(spotify_poll_t *p, int64_t now_ms, bool ok, int retry_after_s)
{
    if (!p) {
        return;
    }
    p->last_ms = now_ms > 0 ? now_ms : 1;
    if (!p->begun || p->kick_seq == p->seen_seq) {
        p->force_ms = 0;   /* (a kick that came in while this poll ran stays pending) */
    }
    p->begun = false;
    if (ok) {
        p->fails = 0;
        p->backoff_until_ms = 0;
        p->ok_ms = p->last_ms;
        return;
    }
    if (p->fails < 30) {
        p->fails++;
    }
    p->backoff_until_ms = 0;
    if (retry_after_s > 0) {
        if (retry_after_s > SPOTIFY_RETRY_AFTER_MAX_S) {
            retry_after_s = SPOTIFY_RETRY_AFTER_MAX_S;
        }
        p->backoff_until_ms = now_ms + (int64_t)retry_after_s * 1000;
    }
}

void spotify_poll_begin(spotify_poll_t *p)
{
    if (p) {
        p->begun = true;
        p->seen_seq = p->kick_seq;
    }
}

void spotify_poll_reset(spotify_poll_t *p)
{
    memset(p, 0, sizeof(*p));
}

void spotify_poll_back_off(spotify_poll_t *p, int64_t now_ms, int retry_after_s)
{
    const int64_t until = now_ms + spotify_retry_ms(retry_after_s > 0 ? retry_after_s : -1);
    p->backoff_until_ms = until > p->backoff_until_ms ? until : p->backoff_until_ms;
}

void spotify_poll_awake(spotify_poll_t *p, int64_t now_ms)
{
    p->awake_until_ms = now_ms + SPOTIFY_POLL_AWAKE_MS;   /* also ends the long wait that has begun */
}

void spotify_poll_kick(spotify_poll_t *p, int64_t now_ms, int delay_ms)
{
    if (!p) {
        return;
    }
    p->kick_seq++;
    spotify_poll_awake(p, now_ms);
    int64_t at = now_ms + (delay_ms > 0 ? delay_ms : 0);
    if (!p->force_ms || at < p->force_ms) {
        p->force_ms = at > 0 ? at : 1;
    }
}

int spotify_poll_wait_ms(const spotify_poll_t *p, int64_t now_ms, bool needed)
{
    if (!p || !needed) {
        return 1000;
    }
    int64_t w = until_due(p, now_ms);
    return w <= 0 ? 0 : (w > 1000 ? 1000 : (int)w);
}
