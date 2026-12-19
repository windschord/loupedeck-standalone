#include "spotify_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SET_ERR(...) do { if (err && err_len) { snprintf(err, err_len, __VA_ARGS__); } } while (0)

static const char *const OP_NAMES[SPOTIFY_OP_COUNT] = {
    "play_pause", "play", "pause", "next", "prev", "volume_up", "volume_down", "volume_set", "shuffle", "repeat",
};

int spotify_op_parse(const char *s)
{
    if (!s) {
        return -1;
    }
    for (int i = 0; i < SPOTIFY_OP_COUNT; i++) {
        if (strcmp(s, OP_NAMES[i]) == 0) {
            return i;
        }
    }
    return -1;
}

const char *spotify_op_name(spotify_op_t op)
{
    return (unsigned)op < SPOTIFY_OP_COUNT ? OP_NAMES[op] : "?";
}

static bool is_int_in(const cJSON *n, int lo, int hi, int *out)
{
    if (!cJSON_IsNumber(n) || n->valuedouble < lo || n->valuedouble > hi || n->valuedouble != (double)(int)n->valuedouble) {
        return false;
    }
    *out = (int)n->valuedouble;
    return true;
}

static bool device_id_valid(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= SPOTIFY_DEVICE_ID_MAX) {
        return false;
    }
    for (; *s; s++) {
        char c = *s;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool spotify_cmd_from_json(const cJSON *a, spotify_cmd_t *out, char *err, size_t err_len)
{
    spotify_cmd_t c;
    memset(&c, 0, sizeof(c));
    c.step = SPOTIFY_STEP_DEFAULT;
    const cJSON *op = cJSON_GetObjectItem(a, "op");
    const cJSON *step = cJSON_GetObjectItem(a, "step");
    const cJSON *value = cJSON_GetObjectItem(a, "value");
    const cJSON *dev = cJSON_GetObjectItem(a, "device_id");
    int o = cJSON_IsString(op) ? spotify_op_parse(op->valuestring) : -1;
    if (o < 0) {
        SET_ERR("spotify: op must be one of play_pause|play|pause|next|prev|volume_up|volume_down|volume_set|shuffle|repeat");
        return false;
    }
    c.op = (spotify_op_t)o;
    if (step && !is_int_in(step, 1, 100, &c.step)) {
        SET_ERR("spotify: step must be an integer 1..100");
        return false;
    }
    if (value && !is_int_in(value, 0, 100, &c.value)) {
        SET_ERR("spotify: value must be an integer 0..100");
        return false;
    }
    if (c.op == SPOTIFY_OP_VOLUME_SET && !value) {
        SET_ERR("spotify: volume_set needs \"value\" (0..100)");
        return false;
    }
    if (dev) {
        if (!cJSON_IsString(dev) || !device_id_valid(dev->valuestring)) {
            SET_ERR("spotify: device_id must be a string of [A-Za-z0-9_-] (max %d)", SPOTIFY_DEVICE_ID_MAX - 1);
            return false;
        }
        strcpy(c.device_id, dev->valuestring);
    }
    if (out) {
        *out = c;
    }
    return true;
}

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

/* ---------------------------------------------------------------- PKCE / OAuth */

int spotify_b64url(const uint8_t *in, size_t n, char *out, size_t cap)
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t need = (n / 3) * 4 + (n % 3 == 0 ? 0 : (n % 3) + 1);
    if (!out || cap < need + 1) {
        return -1;
    }
    size_t o = 0;
    size_t i = 0;
    for (; i + 3 <= n; i += 3) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        out[o++] = T[(v >> 18) & 63];
        out[o++] = T[(v >> 12) & 63];
        out[o++] = T[(v >> 6) & 63];
        out[o++] = T[v & 63];
    }
    if (n - i == 1) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = T[(v >> 18) & 63];
        out[o++] = T[(v >> 12) & 63];
    } else if (n - i == 2) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
        out[o++] = T[(v >> 18) & 63];
        out[o++] = T[(v >> 12) & 63];
        out[o++] = T[(v >> 6) & 63];
    }
    out[o] = 0;
    return (int)o;
}

bool spotify_verifier_valid(const char *v)
{
    if (!v) {
        return false;
    }
    size_t n = strlen(v);
    if (n < 43 || n > 128) {
        return false;
    }
    for (; *v; v++) {
        char c = *v;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '.' ||
              c == '_' || c == '~')) {
            return false;
        }
    }
    return true;
}

bool spotify_client_id_valid(const char *id)
{
    if (!id) {
        return false;
    }
    size_t n = strlen(id);
    if (n < 8 || n > SPOTIFY_CLIENT_ID_MAX) {
        return false;
    }
    for (; *id; id++) {
        char c = *id;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
            return false;
        }
    }
    return true;
}

int spotify_urlencode(const char *in, char *out, size_t cap)
{
    static const char HEX[] = "0123456789ABCDEF";
    size_t o = 0;
    if (!in || !out || cap == 0) {
        return -1;
    }
    for (; *in; in++) {
        unsigned char c = (unsigned char)*in;
        bool keep = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '.' ||
                    c == '_' || c == '~';
        if (o + (keep ? 1 : 3) + 1 > cap) {
            return -1;
        }
        if (keep) {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = HEX[c >> 4];
            out[o++] = HEX[c & 15];
        }
    }
    out[o] = 0;
    return (int)o;
}

/* Appends "&key=urlencode(value)" ('&' omitted for the first pair). false when out is full. */
static bool append_kv(char *out, size_t cap, size_t *len, const char *key, const char *value)
{
    size_t kl = strlen(key);
    size_t need = *len + (*len ? 1 : 0) + kl + 1;
    if (need + 1 > cap) {
        return false;
    }
    if (*len) {
        out[(*len)++] = '&';
    }
    memcpy(out + *len, key, kl);
    *len += kl;
    out[(*len)++] = '=';
    int n = spotify_urlencode(value, out + *len, cap - *len);
    if (n < 0) {
        return false;
    }
    *len += (size_t)n;
    return true;
}

int spotify_build_authorize_url(const char *client_id, const char *challenge, const char *state, char *out, size_t cap)
{
    static const char BASE[] = "https://accounts.spotify.com/authorize?";
    size_t bl = sizeof(BASE) - 1;
    if (!client_id || !challenge || !state || !out || cap <= bl) {
        return -1;
    }
    memcpy(out, BASE, bl);
    size_t len = 0;
    char *q = out + bl;
    size_t qcap = cap - bl;
    if (!append_kv(q, qcap, &len, "client_id", client_id) || !append_kv(q, qcap, &len, "response_type", "code") ||
        !append_kv(q, qcap, &len, "redirect_uri", SPOTIFY_REDIRECT_URI) ||
        !append_kv(q, qcap, &len, "code_challenge_method", "S256") ||
        !append_kv(q, qcap, &len, "code_challenge", challenge) || !append_kv(q, qcap, &len, "state", state) ||
        !append_kv(q, qcap, &len, "scope", SPOTIFY_SCOPES)) {
        return -1;
    }
    return (int)(bl + len);
}

int spotify_build_token_form_code(const char *client_id, const char *code, const char *verifier, char *out, size_t cap)
{
    size_t len = 0;
    if (!client_id || !code || !verifier || !out || cap == 0) {
        return -1;
    }
    if (!append_kv(out, cap, &len, "grant_type", "authorization_code") || !append_kv(out, cap, &len, "code", code) ||
        !append_kv(out, cap, &len, "redirect_uri", SPOTIFY_REDIRECT_URI) ||
        !append_kv(out, cap, &len, "client_id", client_id) || !append_kv(out, cap, &len, "code_verifier", verifier)) {
        return -1;
    }
    return (int)len;
}

int spotify_build_token_form_refresh(const char *client_id, const char *refresh_token, char *out, size_t cap)
{
    size_t len = 0;
    if (!client_id || !refresh_token || !out || cap == 0) {
        return -1;
    }
    if (!append_kv(out, cap, &len, "grant_type", "refresh_token") ||
        !append_kv(out, cap, &len, "refresh_token", refresh_token) || !append_kv(out, cap, &len, "client_id", client_id)) {
        return -1;
    }
    return (int)len;
}

static int hexval(char c)
{
    return (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
}

/* Decode s[0..n) (query component: '+' = space) into out. false if it does not fit or has a bad escape. */
static bool pct_decode(const char *s, size_t n, char *out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '%') {
            if (i + 2 >= n) {
                return false;
            }
            int a = hexval(s[i + 1]), b = hexval(s[i + 2]);
            if (a < 0 || b < 0) {
                return false;
            }
            c = (char)((a << 4) | b);
            i += 2;
        } else if (c == '+') {
            c = ' ';
        }
        if (o + 1 >= cap) {
            return false;
        }
        out[o++] = c;
    }
    if (cap == 0) {
        return false;
    }
    out[o] = 0;
    return true;
}

bool spotify_parse_redirect_input(const char *in, const char *expected_state, char *code, size_t code_cap,
                                  char *err, size_t err_len)
{
    if (code && code_cap) {
        code[0] = 0;
    }
    if (!in || !code || code_cap == 0) {
        SET_ERR("入力がありません");
        return false;
    }
    while (*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n') {
        in++;
    }
    size_t len = strlen(in);
    while (len && (in[len - 1] == ' ' || in[len - 1] == '\t' || in[len - 1] == '\r' || in[len - 1] == '\n')) {
        len--;
    }
    if (len == 0) {
        SET_ERR("URL またはコードを貼り付けてください");
        return false;
    }
    if (len > SPOTIFY_INPUT_MAX) {
        SET_ERR("入力が長すぎます");
        return false;
    }
    const char *q = NULL;      /* query string start */
    size_t qlen = 0;
    const char *qm = memchr(in, '?', len);
    if (qm) {
        q = qm + 1;
        qlen = len - (size_t)(q - in);
    } else if (memchr(in, '=', len)) {
        q = in;                /* "code=..&state=.." pasted without the URL part */
        qlen = len;
    }
    if (!q) {                  /* the bare authorization code */
        for (size_t i = 0; i < len; i++) {
            char c = in[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_' ||
                  c == '.' || c == '~')) {
                SET_ERR("貼り付けた内容がURLでもコードでもありません");
                return false;
            }
        }
        if (len + 1 > code_cap) {
            SET_ERR("コードが長すぎます");
            return false;
        }
        memcpy(code, in, len);
        code[len] = 0;
        return true;
    }
    const char *hash = memchr(q, '#', qlen);
    if (hash) {
        qlen = (size_t)(hash - q);
    }
    char state[96] = "", errp[64] = "";
    bool have_code = false, have_state = false;
    size_t i = 0;
    while (i < qlen) {
        size_t e = i;
        while (e < qlen && q[e] != '&') {
            e++;
        }
        const char *eq = memchr(q + i, '=', e - i);
        if (eq) {
            size_t kl = (size_t)(eq - (q + i));
            const char *v = eq + 1;
            size_t vl = e - i - kl - 1;
            if (kl == 4 && !strncmp(q + i, "code", 4)) {
                if (!pct_decode(v, vl, code, code_cap)) {
                    SET_ERR("code が不正です");
                    code[0] = 0;
                    return false;
                }
                have_code = code[0] != 0;
            } else if (kl == 5 && !strncmp(q + i, "state", 5)) {
                if (!pct_decode(v, vl, state, sizeof(state))) {
                    SET_ERR("state が不正です");
                    code[0] = 0;
                    return false;
                }
                have_state = true;
            } else if (kl == 5 && !strncmp(q + i, "error", 5)) {
                if (!pct_decode(v, vl, errp, sizeof(errp))) {
                    strcpy(errp, "?");
                }
            }
        }
        i = e + 1;
    }
    if (errp[0]) {
        SET_ERR("Spotify が認可を拒否しました (error=%s)。最初からやり直してください", errp);
        code[0] = 0;
        return false;
    }
    if (!have_code) {
        SET_ERR("URL に code= がありません");
        return false;
    }
    if (have_state && (!expected_state || strcmp(state, expected_state) != 0)) {
        SET_ERR("state が一致しません。「認可を開始」からやり直してください");
        code[0] = 0;
        return false;
    }
    return true;
}

/* ---------------------------------------------------------------- Web API JSON */

/* strlcpy that never cuts a UTF-8 sequence in half. */
static void copy_utf8(char *dst, size_t cap, const char *src)
{
    if (cap == 0) {
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

static void append_utf8(char *dst, size_t cap, const char *src)
{
    size_t l = strlen(dst);
    if (l + 1 < cap) {
        copy_utf8(dst + l, cap - l, src);
    }
}

static const char *str_of(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

bool spotify_parse_player(const char *json, spotify_np_t *out)
{
    memset(out, 0, sizeof(*out));
    out->volume = -1;
    strcpy(out->repeat, "off");
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }
    out->active = true;
    out->is_playing = cJSON_IsTrue(cJSON_GetObjectItem(root, "is_playing"));
    out->shuffle = cJSON_IsTrue(cJSON_GetObjectItem(root, "shuffle_state"));
    const char *rep = str_of(root, "repeat_state");
    if (rep && (!strcmp(rep, "off") || !strcmp(rep, "context") || !strcmp(rep, "track"))) {
        strcpy(out->repeat, rep);
    }
    const cJSON *dev = cJSON_GetObjectItem(root, "device");
    if (cJSON_IsObject(dev)) {
        const char *dn = str_of(dev, "name");
        if (dn) {
            copy_utf8(out->device, sizeof(out->device), dn);
        }
        const cJSON *vp = cJSON_GetObjectItem(dev, "volume_percent");
        if (cJSON_IsNumber(vp)) {
            out->volume = spotify_clamp_volume((int)vp->valuedouble);
        }
    }
    const cJSON *item = cJSON_GetObjectItem(root, "item");
    if (cJSON_IsObject(item)) {
        const char *nm = str_of(item, "name");
        if (nm) {
            copy_utf8(out->title, sizeof(out->title), nm);
        }
        const cJSON *artists = cJSON_GetObjectItem(item, "artists");
        const cJSON *ar;
        cJSON_ArrayForEach(ar, artists) {
            const char *an = str_of(ar, "name");
            if (an) {
                if (out->artist[0]) {
                    append_utf8(out->artist, sizeof(out->artist), ", ");
                }
                append_utf8(out->artist, sizeof(out->artist), an);
            }
        }
        size_t al = strlen(out->artist);
        if (al >= 2 && !strcmp(out->artist + al - 2, ", ")) {   /* the next name did not fit */
            out->artist[al - 2] = 0;
        }
        if (!out->artist[0]) {   /* podcast episode: the show */
            const char *sn = str_of(cJSON_GetObjectItem(item, "show"), "name");
            if (sn) {
                copy_utf8(out->artist, sizeof(out->artist), sn);
            }
        }
    }
    cJSON_Delete(root);
    return true;
}

bool spotify_parse_token(const char *json, char *access, size_t access_cap, char *refresh, size_t refresh_cap,
                         int *expires_in)
{
    if (access && access_cap) {
        access[0] = 0;
    }
    if (refresh && refresh_cap) {
        refresh[0] = 0;
    }
    if (expires_in) {
        *expires_in = 3600;
    }
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }
    const char *at = str_of(root, "access_token");
    const char *rt = str_of(root, "refresh_token");
    bool ok = at && at[0] && strlen(at) < access_cap;
    if (ok) {
        strcpy(access, at);
        if (rt && rt[0] && strlen(rt) < refresh_cap) {
            strcpy(refresh, rt);
        }
        const cJSON *ex = cJSON_GetObjectItem(root, "expires_in");
        if (cJSON_IsNumber(ex) && ex->valuedouble >= 1 && ex->valuedouble <= 86400) {
            *expires_in = (int)ex->valuedouble;
        }
    }
    cJSON_Delete(root);
    return ok;
}

void spotify_parse_api_error(const char *json, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return;
    }
    out[0] = 0;
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (cJSON_IsObject(root)) {
        const cJSON *e = cJSON_GetObjectItem(root, "error");
        const char *s = NULL;
        if (cJSON_IsObject(e)) {
            s = str_of(e, "reason");
            if (!s || !s[0]) {
                s = str_of(e, "message");
            }
        } else if (cJSON_IsString(e)) {
            s = str_of(root, "error_description");
            if (!s || !s[0]) {
                s = e->valuestring;
            }
        }
        if (s) {
            copy_utf8(out, cap, s);
        }
    }
    cJSON_Delete(root);
}
