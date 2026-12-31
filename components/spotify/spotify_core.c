#include "spotify_core.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SET_ERR(...) do { if (err && err_len) { snprintf(err, err_len, __VA_ARGS__); } } while (0)

/* ---------------------------------------------------------------- tables */

const svc_oauth_t SPOTIFY_OAUTH = {
    .authorize_url = "https://accounts.spotify.com/authorize",
    .token_url = "https://accounts.spotify.com/api/token",
    .redirect_uri = SPOTIFY_REDIRECT_URI,
    .scopes = SPOTIFY_SCOPES,
};

static const svc_param_t P_STEP[] = {
    { .name = "step", .label = "音量の刻み (%)", .type = SVC_P_INT, .min = 1, .max = 100, .def = SPOTIFY_VOLUME_STEP_DEFAULT },
};
static const svc_param_t P_VOLUME_SET[] = {
    { .name = "value", .label = "音量 (%)", .type = SVC_P_INT, .required = true, .min = 0, .max = 100, .def = 50 },
};
static const svc_param_t P_TRACK[] = {
    { .name = "uri", .label = "曲の URI / URL", .type = SVC_P_URI, .required = true, .max_len = 200,
      .hint = "spotify:track:... または https://open.spotify.com/track/...", .check = spotify_check_playable },
};
static const svc_param_t P_CONTEXT[] = {
    { .name = "uri", .label = "プレイリスト / アルバムの URI / URL", .type = SVC_P_URI, .required = true, .max_len = 200,
      .hint = "spotify:playlist:... または https://open.spotify.com/playlist/...", .check = spotify_check_context },
};
static const svc_param_t P_NOWPLAYING[] = {
    { .name = "caption", .label = "ジャケットの下に出す文字", .type = SVC_P_ENUM, .choices = "none|title|artist",
      .choice_labels = "なし|曲名|アーティスト" },
};
static const svc_param_t P_TRACKLIST[] = {
    { .name = "uri", .label = "表示するプレイリスト / アルバム (空欄なら再生中のもの)", .type = SVC_P_URI, .max_len = 200,
      .hint = "spotify:playlist:... または https://open.spotify.com/album/...", .check = spotify_check_context },
};
static const svc_param_t P_DEVICE[] = {
    { .name = "device", .label = "デバイス名 または ID", .type = SVC_P_STRING, .required = true, .max_len = 64,
      .hint = "例: Living Room" },
};

const svc_op_t SPOTIFY_OPS[SPOTIFY_NOPS] = {
    { "play_pause", "再生 / 一時停止", SVC_IN_ANY, NULL, 0 },
    { "play", "再生", SVC_IN_ANY, NULL, 0 },
    { "pause", "一時停止", SVC_IN_ANY, NULL, 0 },
    { "next", "次の曲", SVC_IN_ANY, NULL, 0 },
    { "prev", "前の曲", SVC_IN_ANY, NULL, 0 },
    { "volume_up", "音量を上げる", SVC_IN_ANY, P_STEP, 1 },
    { "volume_down", "音量を下げる", SVC_IN_ANY, P_STEP, 1 },
    { "volume_set", "音量を指定", SVC_IN_KEY | SVC_IN_KNOB_PRESS, P_VOLUME_SET, 1 },
    { "shuffle", "シャッフル切替", SVC_IN_KEY | SVC_IN_KNOB_PRESS, NULL, 0 },
    { "repeat", "リピート切替", SVC_IN_KEY | SVC_IN_KNOB_PRESS, NULL, 0 },
    { "play_track", "曲を再生", SVC_IN_KEY | SVC_IN_KNOB_PRESS, P_TRACK, 1 },
    { "play_playlist", "プレイリスト / アルバムを再生", SVC_IN_KEY | SVC_IN_KNOB_PRESS, P_CONTEXT, 1 },
    { "transfer_device", "再生デバイスを切替", SVC_IN_KEY | SVC_IN_KNOB_PRESS, P_DEVICE, 1 },
    { "now_playing", "再生中のジャケット表示 (押すと再生 / 一時停止)", SVC_IN_KEY, P_NOWPLAYING, 1 },
    { "track_list_page", "曲リストのページを開く", SVC_IN_KEY | SVC_IN_KNOB_PRESS, P_TRACKLIST, 1 },
};

static const svc_param_t PM_VOLUME[] = {
    { .name = "step", .label = "1 目盛りの音量 (%)", .type = SVC_P_INT, .min = 1, .max = 25, .def = 2 },
};
static const svc_param_t PM_SEEK[] = {
    { .name = "seconds", .label = "1 目盛りの秒数", .type = SVC_P_INT, .min = 1, .max = 120, .def = 10 },
};
static const svc_param_t PM_PLAYLIST[] = {
    { .name = "uris", .label = "固定のプレイリスト (1 行 1 件、空欄なら自分のプレイリスト)", .type = SVC_P_URILIST, .max_len = 200,
      .max_items = 8, .hint = "spotify:playlist:...", .check = spotify_check_context },
};

const svc_mode_t SPOTIFY_MODES[SPOTIFY_NMODES] = {
    { "track", "曲送り", SVC_MODE_DELTA, 300, NULL, 0, SVC_SYM_AUDIO, SVC_BROWSE_NONE, "music" },
    { "playlist", "プレイリスト", SVC_MODE_SELECT, SVC_DIAL_CANCEL_MS, PM_PLAYLIST, 1, SVC_SYM_LIST, SVC_BROWSE_PARENT, "list-music" },
    { "song", "プレイリストの曲", SVC_MODE_SELECT, SVC_DIAL_CANCEL_MS, NULL, 0, SVC_SYM_AUDIO, SVC_BROWSE_CHILD, "music" },
    { "device", "デバイス", SVC_MODE_SELECT, SVC_DIAL_CANCEL_MS, NULL, 0, SVC_SYM_WIFI, SVC_BROWSE_NONE, "monitor-speaker" },
    { "volume", "音量", SVC_MODE_DELTA, 500, PM_VOLUME, 1, SVC_SYM_VOLUME_MAX, SVC_BROWSE_NONE, "volume-2" },
    { "seek", "シーク", SVC_MODE_DELTA, 500, PM_SEEK, 1, SVC_SYM_NEXT, SVC_BROWSE_NONE, "timer" },
};

/* ---------------------------------------------------------------- URI / URL */

static const struct { const char *name; unsigned bit; } TYPES[] = {
    { "track", SPOTIFY_T_TRACK }, { "episode", SPOTIFY_T_EPISODE }, { "album", SPOTIFY_T_ALBUM },
    { "playlist", SPOTIFY_T_PLAYLIST }, { "artist", SPOTIFY_T_ARTIST }, { "show", SPOTIFY_T_SHOW },
};

static unsigned type_bit(const char *s, size_t n)
{
    for (size_t i = 0; i < sizeof(TYPES) / sizeof(TYPES[0]); i++) {
        if (strlen(TYPES[i].name) == n && !strncmp(TYPES[i].name, s, n)) {
            return TYPES[i].bit;
        }
    }
    return 0;
}

static bool id_ok(const char *s, size_t n)
{
    if (n != 22) {   /* Spotify IDs are 22 base62 characters */
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!isalnum((unsigned char)s[i])) {
            return false;
        }
    }
    return true;
}

static bool ci_prefix(const char *s, const char *prefix)
{
    for (; *prefix; s++, prefix++) {
        if (tolower((unsigned char)*s) != *prefix) {
            return false;
        }
    }
    return true;
}

unsigned spotify_normalize_uri(const char *in, unsigned allowed, char *out, size_t cap, char *err, size_t err_len)
{
    if (out && cap) {
        out[0] = 0;
    }
    if (!in || !out || cap < SPOTIFY_URI_MAX) {
        SET_ERR("URI を指定してください");
        return 0;
    }
    while (*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n') {
        in++;
    }
    size_t len = strlen(in);
    while (len && (in[len - 1] == ' ' || in[len - 1] == '\t' || in[len - 1] == '\r' || in[len - 1] == '\n')) {
        len--;
    }
    if (len == 0 || len > 300) {
        SET_ERR("URI を指定してください (300 文字以内)");
        return 0;
    }
    char buf[304];
    memcpy(buf, in, len);
    buf[len] = 0;
    unsigned bit = 0;
    const char *id = NULL;
    size_t idl = 0;
    if (ci_prefix(buf, "spotify:")) {
        /* spotify:TYPE:ID or the legacy spotify:user:NAME:playlist:ID */
        char *seg[6];
        int n = 0;
        char *p = buf;
        while (n < 6) {
            seg[n++] = p;
            char *c = strchr(p, ':');
            if (!c) {
                break;
            }
            *c = 0;
            p = c + 1;
        }
        if (n == 3) {
            bit = type_bit(seg[1], strlen(seg[1]));
            id = seg[2];
        } else if (n == 5 && !strcmp(seg[1], "user") && !strcmp(seg[3], "playlist")) {
            bit = SPOTIFY_T_PLAYLIST;
            id = seg[4];
        }
    } else {
        char *p = buf;
        if (ci_prefix(p, "https://")) {
            p += 8;
        } else if (ci_prefix(p, "http://")) {
            p += 7;
        }
        if (!ci_prefix(p, "open.spotify.com/")) {
            SET_ERR("Spotify の URI (spotify:track:...) か open.spotify.com の URL を指定してください");
            return 0;
        }
        p += 17;
        char *q = strpbrk(p, "?#");
        if (q) {
            *q = 0;
        }
        char *seg[8], *sp = NULL;
        int n = 0;
        for (char *t = strtok_r(p, "/", &sp); t && n < 8; t = strtok_r(NULL, "/", &sp)) {
            seg[n++] = t;
        }
        int i = 0;
        if (i < n && !strncmp(seg[i], "intl-", 5)) {
            i++;
        }
        if (i < n && !strcmp(seg[i], "embed")) {
            i++;
        }
        if (i + 1 < n && !strcmp(seg[i], "user")) {
            i += 2;
        }
        if (i + 2 == n) {
            bit = type_bit(seg[i], strlen(seg[i]));
            id = seg[i + 1];
        }
    }
    if (!bit || !id) {
        SET_ERR("Spotify の URI / URL として解釈できません");
        return 0;
    }
    idl = strlen(id);
    if (!id_ok(id, idl)) {
        SET_ERR("Spotify の ID が不正です (英数字 22 文字)");
        return 0;
    }
    if (!(bit & allowed)) {
        SET_ERR((allowed & SPOTIFY_T_TRACK) ? "曲 (track) の URI / URL を指定してください"
                                            : "プレイリスト / アルバム / アーティスト / 番組の URI / URL を指定してください");
        return 0;
    }
    const char *tn = "";
    for (size_t i = 0; i < sizeof(TYPES) / sizeof(TYPES[0]); i++) {
        if (TYPES[i].bit == bit) {
            tn = TYPES[i].name;
        }
    }
    snprintf(out, cap, "spotify:%s:%s", tn, id);
    return bit;
}

bool spotify_check_playable(const char *v, char *err, size_t err_len)
{
    char o[SPOTIFY_URI_MAX];
    return spotify_normalize_uri(v, SPOTIFY_T_PLAYABLE, o, sizeof(o), err, err_len) != 0;
}

bool spotify_check_context(const char *v, char *err, size_t err_len)
{
    char o[SPOTIFY_URI_MAX];
    return spotify_normalize_uri(v, SPOTIFY_T_CONTEXT, o, sizeof(o), err, err_len) != 0;
}

bool spotify_playlist_id(const char *uri, char *id, size_t cap)
{
    if (!uri || !id || cap < 23 || strncmp(uri, "spotify:playlist:", 17) != 0 || !id_ok(uri + 17, strlen(uri + 17))) {
        return false;
    }
    strcpy(id, uri + 17);
    return true;
}

/* ---------------------------------------------------------------- value helpers */

int spotify_clamp_volume(int v)
{
    return v < 0 ? 0 : (v > 100 ? 100 : v);
}

int spotify_volume_step(int cur, int delta)
{
    long v = (long)cur + (long)delta;
    return v < 0 ? 0 : (v > 100 ? 100 : (int)v);
}

const char *spotify_repeat_next(const char *cur)
{
    if (cur && strcmp(cur, "off") == 0) {
        return "context";
    }
    if (cur && strcmp(cur, "context") == 0) {
        return "track";
    }
    if (cur && strcmp(cur, "track") == 0) {
        return "off";
    }
    return "context";
}

int spotify_seek_target_ms(int progress_ms, int duration_ms, int delta_s)
{
    long long v = (long long)(progress_ms < 0 ? 0 : progress_ms) + (long long)delta_s * 1000;
    if (v < 0) {
        v = 0;
    }
    if (duration_ms > 0 && v > duration_ms) {
        v = duration_ms;
    }
    return v > 2000000000LL ? 2000000000 : (int)v;
}

/* ---------------------------------------------------------------- request bodies */

static char *body_one(const char *key, const char *val, bool array, bool with_play)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return NULL;
    }
    bool ok = true;
    if (array) {
        cJSON *a = cJSON_AddArrayToObject(o, key);
        cJSON *it = a ? cJSON_CreateString(val) : NULL;
        if (!it) {
            ok = false;
        } else if (!cJSON_AddItemToArray(a, it)) {
            cJSON_Delete(it);
            ok = false;
        }
    } else {
        ok = cJSON_AddStringToObject(o, key, val) != NULL;
    }
    if (ok && with_play) {
        ok = cJSON_AddBoolToObject(o, "play", true) != NULL;
    }
    char *t = ok ? cJSON_PrintUnformatted(o) : NULL;
    cJSON_Delete(o);
    return t;
}

char *spotify_body_play_uri(const char *uri)
{
    return uri ? body_one("uris", uri, true, false) : NULL;
}

char *spotify_body_play_context(const char *uri)
{
    return uri ? body_one("context_uri", uri, false, false) : NULL;
}

char *spotify_body_transfer(const char *device_id)
{
    return device_id ? body_one("device_ids", device_id, true, true) : NULL;
}

/* ---------------------------------------------------------------- Web API JSON */

static const char *str_of(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static void append_utf8(char *dst, size_t cap, const char *src)
{
    size_t l = strlen(dst);
    if (l + 1 < cap) {
        svc_utf8_copy(dst + l, cap - l, src);
    }
}


bool spotify_pick_image(const cJSON *images, int min_px, char *url, size_t cap)
{
    if (!url || cap == 0) {
        return false;
    }
    url[0] = 0;
    const char *best = NULL;
    int best_w = 0;
    bool best_covers = false;
    const cJSON *im;
    cJSON_ArrayForEach(im, images) {
        const char *u = str_of(im, "url");
        if (!u || !svc_img_url_ok(u) || strlen(u) >= cap) {
            continue;
        }
        const cJSON *wj = cJSON_GetObjectItem(im, "width");
        int w = cJSON_IsNumber(wj) && wj->valuedouble > 0 && wj->valuedouble < 100000 ? (int)wj->valuedouble : 0;
        bool covers = w >= min_px;
        bool better;
        if (!best) {
            better = true;
        } else if (covers != best_covers) {
            better = covers;                                   /* any covering image beats one that is too small */
        } else if (covers) {
            better = w < best_w;                               /* both cover: the smaller (cheaper) one */
        } else {
            better = w > best_w;                               /* neither covers: the largest */
        }
        if (better) {
            best = u;
            best_w = w;
            best_covers = covers;
        }
    }
    if (!best) {
        return false;
    }
    strcpy(url, best);
    return true;
}

bool spotify_parse_player(const char *json, spotify_np_t *out)
{
    memset(out, 0, sizeof(*out));
    out->volume = -1;
    out->progress_ms = out->duration_ms = -1;
    strcpy(out->repeat, "off");
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }
    out->active = true;
    out->progress_ms = -1;
    out->duration_ms = -1;
    const cJSON *prog = cJSON_GetObjectItem(root, "progress_ms");
    if (cJSON_IsNumber(prog) && prog->valuedouble >= 0 && prog->valuedouble < 2e9) {
        out->progress_ms = (int)prog->valuedouble;
    }
    out->is_playing = cJSON_IsTrue(cJSON_GetObjectItem(root, "is_playing"));
    out->shuffle = cJSON_IsTrue(cJSON_GetObjectItem(root, "shuffle_state"));
    const char *rep = str_of(root, "repeat_state");
    if (rep && (!strcmp(rep, "off") || !strcmp(rep, "context") || !strcmp(rep, "track"))) {
        strcpy(out->repeat, rep);
    }
    const char *ctx = str_of(cJSON_GetObjectItem(root, "context"), "uri");
    if (ctx) {
        char norm[SPOTIFY_URI_MAX];
        if (spotify_normalize_uri(ctx, SPOTIFY_T_CONTEXT, norm, sizeof(norm), NULL, 0)) {
            strcpy(out->context_uri, norm);   /* e.g. spotify:user:NAME:collection (liked songs) is not a playable context: left empty */
        }
    }
    const cJSON *dev = cJSON_GetObjectItem(root, "device");
    if (cJSON_IsObject(dev)) {
        const char *dn = str_of(dev, "name");
        if (dn) {
            svc_utf8_copy(out->device, sizeof(out->device), dn);
        }
        const cJSON *vp = cJSON_GetObjectItem(dev, "volume_percent");
        if (cJSON_IsNumber(vp)) {
            out->volume = spotify_clamp_volume((int)vp->valuedouble);
        }
    }
    const cJSON *item = cJSON_GetObjectItem(root, "item");
    if (cJSON_IsObject(item)) {
        const cJSON *dur = cJSON_GetObjectItem(item, "duration_ms");
        if (cJSON_IsNumber(dur) && dur->valuedouble >= 0 && dur->valuedouble < 2e9) {
            out->duration_ms = (int)dur->valuedouble;
        }
        const char *nm = str_of(item, "name");
        if (nm) {
            svc_utf8_copy(out->title, sizeof(out->title), nm);
        }
        const char *turi = str_of(item, "uri");
        if (turi) {
            spotify_normalize_uri(turi, SPOTIFY_T_PLAYABLE, out->track_uri, sizeof(out->track_uri), NULL, 0);
        }
        const cJSON *art = cJSON_GetObjectItem(cJSON_GetObjectItem(item, "album"), "images");   /* tracks */
        if (!cJSON_IsArray(art)) {
            art = cJSON_GetObjectItem(item, "images");                                         /* episodes */
        }
        if (!cJSON_IsArray(art)) {
            art = cJSON_GetObjectItem(cJSON_GetObjectItem(item, "show"), "images");
        }
        spotify_pick_image(art, SPOTIFY_ART_MIN_PX, out->art, sizeof(out->art));
        const cJSON *artists = cJSON_GetObjectItem(item, "artists");
        const cJSON *ar;
        cJSON_ArrayForEach(ar, artists) {
            const char *an = str_of(ar, "name");
            if (an && an[0]) {
                size_t before = strlen(out->artist);
                if (before) {
                    append_utf8(out->artist, sizeof(out->artist), ", ");
                }
                size_t mid = strlen(out->artist);
                append_utf8(out->artist, sizeof(out->artist), an);
                if (strlen(out->artist) == mid) {   /* not even one character of the next name fits: drop the separator too */
                    out->artist[before] = 0;
                }
            }
        }
        if (!out->artist[0]) {   /* podcast episode: the show */
            const char *sn = str_of(cJSON_GetObjectItem(item, "show"), "name");
            if (sn) {
                svc_utf8_copy(out->artist, sizeof(out->artist), sn);
            }
        }
    }
    cJSON_Delete(root);
    return true;
}


int spotify_parse_playlists(const char *json, spotify_playlist_t *out, int max)
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return -1;
    }
    int n = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(root, "items")) {
        const char *nm = str_of(it, "name");
        const char *uri = str_of(it, "uri");   /* items can be null for removed playlists */
        char norm[SPOTIFY_URI_MAX];
        if (n >= max || !nm || !nm[0] || !uri || !spotify_normalize_uri(uri, SPOTIFY_T_PLAYLIST, norm, sizeof(norm), NULL, 0)) {
            continue;
        }
        svc_utf8_copy(out[n].name, sizeof(out[n].name), nm);
        strcpy(out[n].uri, norm);
        spotify_pick_image(cJSON_GetObjectItem(it, "images"), SPOTIFY_ART_MIN_PX, out[n].art, sizeof(out[n].art));   /* null: no picture */
        n++;
    }
    cJSON_Delete(root);
    return n;
}

bool spotify_playlists_more(const char *json)
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    const char *nx = cJSON_IsObject(root) ? str_of(root, "next") : NULL;
    bool more = nx && nx[0];
    cJSON_Delete(root);
    return more;
}

int spotify_parse_devices(const char *json, spotify_device_t *out, int max)
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return -1;
    }
    int n = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(root, "devices")) {
        const char *id = str_of(it, "id");
        const char *nm = str_of(it, "name");
        if (n >= max || !id || !id[0] || strlen(id) >= sizeof(out[n].id) || !nm || cJSON_IsTrue(cJSON_GetObjectItem(it, "is_restricted"))) {
            continue;   /* no id (e.g. some web players) or restricted: cannot be controlled by the API */
        }
        svc_utf8_copy(out[n].name, sizeof(out[n].name), nm);
        strcpy(out[n].id, id);
        out[n].active = cJSON_IsTrue(cJSON_GetObjectItem(it, "is_active"));
        const cJSON *vp = cJSON_GetObjectItem(it, "volume_percent");
        out[n].volume = cJSON_IsNumber(vp) ? spotify_clamp_volume((int)vp->valuedouble) : -1;
        n++;
    }
    cJSON_Delete(root);
    return n;
}

bool spotify_parse_name(const char *json, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return false;
    }
    out[0] = 0;
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    const char *nm = cJSON_IsObject(root) ? str_of(root, "name") : NULL;
    if (nm && nm[0]) {
        svc_utf8_copy(out, cap, nm);
    }
    cJSON_Delete(root);
    return out[0] != 0;
}

static bool ci_equal(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
    }
    return !*a && !*b;
}

static bool ci_contains(const char *hay, const char *needle)
{
    size_t nl = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < nl && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nl) {
            return true;
        }
    }
    return false;
}

int spotify_find_device(const spotify_device_t *d, int n, const char *query)
{
    if (!d || !query || !query[0]) {
        return -1;
    }
    for (int i = 0; i < n; i++) {
        if (!strcmp(d[i].id, query)) {
            return i;
        }
    }
    for (int i = 0; i < n; i++) {
        if (ci_equal(d[i].name, query)) {
            return i;
        }
    }
    for (int i = 0; i < n; i++) {
        if (ci_contains(d[i].name, query)) {
            return i;
        }
    }
    return -1;
}

int spotify_active_device(const spotify_device_t *d, int n)
{
    for (int i = 0; d && i < n; i++) {
        if (d[i].active) {
            return i;
        }
    }
    return -1;
}

/* ---------------------------------------------------------------- candidate identity per dial binding */

void spotify_cand_set(spotify_cand_t *tab, int nkeys, int key, const char *id)
{
    if (!tab || key < 0 || key >= nkeys) {
        return;
    }
    tab[key].valid = id != NULL;
    if (id) {
        snprintf(tab[key].id, sizeof(tab[key].id), "%s", id);
    } else {
        tab[key].id[0] = 0;
    }
}

int spotify_cand_find_playlist(const spotify_cand_t *tab, int nkeys, int key, const spotify_playlist_t *l, int n)
{
    if (!tab || key < 0 || key >= nkeys || !tab[key].valid) {
        return SPOTIFY_CAND_NONE;
    }
    for (int i = 0; l && i < n; i++) {
        if (!strcmp(l[i].uri, tab[key].id)) {
            return i;
        }
    }
    return -1;
}

int spotify_cand_find_device(const spotify_cand_t *tab, int nkeys, int key, const spotify_device_t *l, int n)
{
    if (!tab || key < 0 || key >= nkeys || !tab[key].valid) {
        return SPOTIFY_CAND_NONE;
    }
    for (int i = 0; l && i < n; i++) {
        if (!strcmp(l[i].id, tab[key].id)) {
            return i;
        }
    }
    return -1;
}
