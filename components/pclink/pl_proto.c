#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cJSON.h"
#include "pl_crypto.h"
#include "pl_proto.h"

static const char *const ERR_NAMES[PL_E_COUNT] = {
    [PL_OK] = "OK",
    [PL_E_BAD_REQUEST] = "BAD_REQUEST",
    [PL_E_TOO_LARGE] = "MSG_TOO_LARGE",
    [PL_E_UNAUTH] = "UNAUTHENTICATED",
    [PL_E_STALE] = "STALE_TIMESTAMP",
    [PL_E_REPLAY] = "REPLAY",
    [PL_E_UI_BAD_TARGET] = "UI_BAD_TARGET",
    [PL_E_UI_BAD_IMAGE] = "UI_BAD_IMAGE",
    [PL_E_UI_TOO_LARGE] = "UI_TOO_LARGE",
    [PL_E_UI_SEQ] = "UI_SEQ",
    [PL_E_UI_HASH] = "UI_HASH",
    [PL_E_INTERNAL] = "INTERNAL",
    [PL_E_RATE_LIMITED] = "RATE_LIMITED",
    [PL_E_NO_CLOCK] = "INTERNAL",
};

const char *pl_err_name(pl_err_t e)
{
    return (e > PL_OK && e < PL_E_COUNT) ? ERR_NAMES[e] : (e == PL_OK ? "OK" : "INTERNAL");
}

pl_err_t pl_err_from_name(const char *s)
{
    for (int i = PL_E_BAD_REQUEST; i < PL_E_COUNT; i++) {
        if (s && strcmp(s, ERR_NAMES[i]) == 0) {
            return (pl_err_t)i;
        }
    }
    return PL_E_INTERNAL;
}

/* ------------------------------------------------------------------ writer */

void pl_w_init(pl_w_t *w, uint8_t *p, size_t cap)
{
    w->p = p;
    w->cap = cap;
    w->len = 0;
    w->over = false;
}

void pl_w_bytes(pl_w_t *w, const void *d, size_t n)
{
    if (w->over || n > w->cap - w->len) {
        w->over = true;
        return;
    }
    if (n) {
        memcpy(w->p + w->len, d, n);
    }
    w->len += n;
}

void pl_w_u8(pl_w_t *w, uint8_t v)
{
    pl_w_bytes(w, &v, 1);
}

void pl_w_u32(pl_w_t *w, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    pl_w_bytes(w, b, 4);
}

void pl_w_u64(pl_w_t *w, uint64_t v)
{
    pl_w_u32(w, (uint32_t)(v >> 32));
    pl_w_u32(w, (uint32_t)v);
}

void pl_w_lp(pl_w_t *w, const void *d, size_t n)
{
    if (n > 0xffffffffu) {
        w->over = true;
        return;
    }
    pl_w_u32(w, (uint32_t)n);
    pl_w_bytes(w, d, n);
}

void pl_w_lps(pl_w_t *w, const char *s)
{
    pl_w_lp(w, s, strlen(s));
}

/* ------------------------------------------------------------------ requests */

static int argcmp(const pl_arg_t *a, const pl_arg_t *b)
{
    size_t la = strlen(a->key), lb = strlen(b->key);
    int c = memcmp(a->key, b->key, la < lb ? la : lb);
    return c ? c : (la > lb) - (la < lb);   /* bytewise ascending, like the reference */
}

size_t pl_canon_request(uint8_t *out, size_t cap, uint32_t v, const char *dev, const char *id, uint64_t ts,
                        const uint8_t nonce[PL_NONCE_LEN], const char *cmd, const pl_arg_t *args, size_t nargs)
{
    if (nargs > PL_ARGS_MAX) {
        return 0;
    }
    const pl_arg_t *ord[PL_ARGS_MAX];
    for (size_t i = 0; i < nargs; i++) {
        ord[i] = &args[i];
        for (size_t j = i; j > 0 && argcmp(ord[j - 1], ord[j]) > 0; j--) {
            const pl_arg_t *t = ord[j];
            ord[j] = ord[j - 1];
            ord[j - 1] = t;
        }
    }
    pl_w_t w;
    pl_w_init(&w, out, cap);
    pl_w_lps(&w, "ldp-agent/v1");
    pl_w_u32(&w, v);
    pl_w_lps(&w, dev);
    pl_w_lps(&w, id);
    pl_w_u64(&w, ts);
    pl_w_bytes(&w, nonce, PL_NONCE_LEN);
    pl_w_lps(&w, cmd);
    pl_w_u32(&w, (uint32_t)nargs);
    for (size_t i = 0; i < nargs; i++) {
        pl_w_lps(&w, ord[i]->key);
        if (ord[i]->list) {
            pl_w_u8(&w, 0x02);
            pl_w_u32(&w, (uint32_t)ord[i]->nlist);
            for (size_t k = 0; k < ord[i]->nlist; k++) {
                pl_w_lps(&w, ord[i]->list[k]);
            }
        } else {
            pl_w_u8(&w, 0x01);
            pl_w_lps(&w, ord[i]->str ? ord[i]->str : "");
        }
    }
    return w.over ? 0 : w.len;
}

static bool put_raw(char *out, size_t cap, size_t *pos, const char *s, size_t n)
{
    if (n > cap - *pos) {
        return false;
    }
    memcpy(out + *pos, s, n);
    *pos += n;
    return true;
}

bool pl_json_str(char *out, size_t cap, size_t *pos, const char *s)
{
    size_t n = strlen(s);
    if (!pl_utf8_valid(s, n) || !put_raw(out, cap, pos, "\"", 1)) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        char tmp[8];
        size_t tl;
        switch (c) {
        case '"': memcpy(tmp, "\\\"", 2); tl = 2; break;
        case '\\': memcpy(tmp, "\\\\", 2); tl = 2; break;
        case '\n': memcpy(tmp, "\\n", 2); tl = 2; break;
        case '\r': memcpy(tmp, "\\r", 2); tl = 2; break;
        case '\t': memcpy(tmp, "\\t", 2); tl = 2; break;
        case '\b': memcpy(tmp, "\\b", 2); tl = 2; break;
        case '\f': memcpy(tmp, "\\f", 2); tl = 2; break;
        default:
            if (c < 0x20) {
                tl = (size_t)snprintf(tmp, sizeof(tmp), "\\u%04x", c);
            } else {
                tmp[0] = (char)c;
                tl = 1;
            }
        }
        if (!put_raw(out, cap, pos, tmp, tl)) {
            return false;
        }
    }
    return put_raw(out, cap, pos, "\"", 1);
}

static bool id_ok(const char *s)
{
    return pl_valid_dev_id(s);
}

pl_err_t pl_build_request(char *out, size_t cap, size_t *outlen, uint8_t *scratch, size_t scratch_cap,
                          const uint8_t *token, const char *dev, const char *id, uint64_t ts,
                          const uint8_t nonce[PL_NONCE_LEN], const char *cmd, const pl_arg_t *args, size_t nargs)
{
    if (!id_ok(dev) || !id_ok(id) || !cmd || !cmd[0] || strlen(cmd) > 32 || nargs > PL_ARGS_MAX) {
        return PL_E_BAD_REQUEST;
    }
    for (size_t i = 0; i < nargs; i++) {
        if (!args[i].key || !args[i].key[0] || (!args[i].str && !args[i].list)) {
            return PL_E_BAD_REQUEST;
        }
    }
    size_t cl = pl_canon_request(scratch, scratch_cap, PL_VERSION, dev, id, ts, nonce, cmd, args, nargs);
    if (cl == 0) {
        return PL_E_TOO_LARGE;
    }
    char nb[32];
    pl_b64_encode(nonce, PL_NONCE_LEN, nb, sizeof(nb));
    size_t p = 0;
    char head[64];
    int hl = snprintf(head, sizeof(head), "{\"v\":%u,\"dev\":", (unsigned)PL_VERSION);
    bool ok = put_raw(out, cap, &p, head, (size_t)hl) && pl_json_str(out, cap, &p, dev) &&
              put_raw(out, cap, &p, ",\"id\":", 6) && pl_json_str(out, cap, &p, id);
    hl = snprintf(head, sizeof(head), ",\"ts\":%llu,\"nonce\":\"%s\",\"cmd\":", (unsigned long long)ts, nb);
    ok = ok && put_raw(out, cap, &p, head, (size_t)hl) && pl_json_str(out, cap, &p, cmd) &&
         put_raw(out, cap, &p, ",\"args\":{", 9);
    /* args in the reference's (sorted) order so the text is byte-identical to the agent's own serialisation */
    const pl_arg_t *ord[PL_ARGS_MAX];
    for (size_t i = 0; i < nargs; i++) {
        ord[i] = &args[i];
        for (size_t j = i; j > 0 && argcmp(ord[j - 1], ord[j]) > 0; j--) {
            const pl_arg_t *t = ord[j];
            ord[j] = ord[j - 1];
            ord[j - 1] = t;
        }
    }
    for (size_t i = 0; ok && i < nargs; i++) {
        ok = (i == 0 || put_raw(out, cap, &p, ",", 1)) && pl_json_str(out, cap, &p, ord[i]->key) && put_raw(out, cap, &p, ":", 1);
        if (ord[i]->list) {
            ok = ok && put_raw(out, cap, &p, "[", 1);
            for (size_t k = 0; ok && k < ord[i]->nlist; k++) {
                ok = (k == 0 || put_raw(out, cap, &p, ",", 1)) && pl_json_str(out, cap, &p, ord[i]->list[k]);
            }
            ok = ok && put_raw(out, cap, &p, "]", 1);
        } else {
            ok = ok && pl_json_str(out, cap, &p, ord[i]->str);
        }
    }
    ok = ok && put_raw(out, cap, &p, "}", 1);
    if (ok && token) {
        uint8_t mac[PL_MAC_LEN];
        char mb[64];
        if (!pl_hmac_sha256(token, PL_TOKEN_LEN, scratch, cl, mac)) {
            pl_wipe(mac, sizeof(mac));
            return PL_E_INTERNAL;       /* never send an unsigned / zero-MAC message */
        }
        pl_b64_encode(mac, sizeof(mac), mb, sizeof(mb));
        ok = put_raw(out, cap, &p, ",\"mac\":\"", 8) && put_raw(out, cap, &p, mb, strlen(mb)) && put_raw(out, cap, &p, "\"", 1);
    }
    ok = ok && put_raw(out, cap, &p, "}", 1) && p < cap;
    if (!ok || p > PL_MAX_MSG) {
        return PL_E_TOO_LARGE;    /* also the (invalid UTF-8) case: nothing is sent either way */
    }
    out[p] = 0;
    if (outlen) {
        *outlen = p;
    }
    return PL_OK;
}

/* ------------------------------------------------------------------ message parsing */

bool pl_label_valid(const char *s, size_t n)
{
    if (n > PL_LABEL_MAX || !pl_utf8_valid(s, n)) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) {
            return false;
        }
        if (c == 0xc2 && i + 1 < n && (unsigned char)s[i + 1] >= 0x80 && (unsigned char)s[i + 1] <= 0x9f) {
            return false;   /* C1 controls */
        }
    }
    return true;
}

bool pl_color_parse(const char *s, uint8_t rgb[3])
{
    if (!s || s[0] != '#' || strlen(s) != 7) {
        return false;
    }
    return pl_unhex(s + 1, 6, rgb, 3);
}

/* Bracket nesting limit before cJSON recurses (string / escape aware). */
static bool depth_ok(const char *s, size_t n, int max)
{
    int d = 0;
    bool in = false, esc = false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (in) {
            if (esc) {
                esc = false;
            } else if (c == '\\') {
                esc = true;
            } else if (c == '"') {
                in = false;
            }
            continue;
        }
        if (c == '"') {
            in = true;
            esc = false;
        } else if (c == '{' || c == '[') {
            if (++d > max) {
                return false;
            }
        } else if (c == '}' || c == ']') {
            d--;
        }
    }
    return true;
}

static const cJSON *get(const cJSON *o, const char *k)
{
    return cJSON_GetObjectItemCaseSensitive(o, k);
}

/* every member of `o` must be one of names[] */
static bool only_fields(const cJSON *o, const char *const *names, size_t n)
{
    for (const cJSON *c = o->child; c; c = c->next) {
        bool known = false;
        for (size_t i = 0; i < n && !known; i++) {
            known = c->string && strcmp(c->string, names[i]) == 0;
        }
        if (!known) {
            return false;
        }
    }
    return true;
}

static bool num_u(const cJSON *j, uint64_t max, uint64_t *out)
{
    if (!cJSON_IsNumber(j)) {
        return false;
    }
    double d = j->valuedouble;
    if (!(d >= 0) || d > (double)max || d != floor(d) || d > 9007199254740991.0) {
        return false;
    }
    *out = (uint64_t)d;
    return true;
}

static bool str_into(const cJSON *j, char *out, size_t cap, size_t min_len)
{
    if (!cJSON_IsString(j) || !j->valuestring) {
        return false;
    }
    size_t n = strlen(j->valuestring);
    if (n < min_len || n >= cap) {
        return false;
    }
    memcpy(out, j->valuestring, n + 1);
    return true;
}

static bool mac_into(const cJSON *j, uint8_t mac[PL_MAC_LEN])
{
    if (!cJSON_IsString(j) || !j->valuestring) {
        return false;
    }
    uint8_t tmp[PL_MAC_LEN + 3];
    int n = pl_b64_decode(j->valuestring, strlen(j->valuestring), tmp, sizeof(tmp));
    if (n != PL_MAC_LEN) {
        return false;
    }
    memcpy(mac, tmp, PL_MAC_LEN);
    return true;
}

static bool target_from(const cJSON *t, pl_target_t *out, pl_err_t *err)
{
    static const char *const f[] = { "kind", "id" };
    uint64_t id;
    if (!cJSON_IsObject(t) || !only_fields(t, f, 2) || !cJSON_IsString(get(t, "kind")) || !num_u(get(t, "id"), 0xffffffffu, &id)) {
        *err = PL_E_BAD_REQUEST;
        return false;
    }
    const char *k = get(t, "kind")->valuestring;
    if (strcmp(k, "key") == 0) {
        out->is_knob = false;
    } else if (strcmp(k, "knob") == 0) {
        out->is_knob = true;
    } else {
        *err = PL_E_BAD_REQUEST;
        return false;
    }
    out->id = (uint32_t)id;    /* the range (§10.1) is checked after the MAC, see pl_target_valid() */
    return true;
}

static pl_err_t parse_response(const cJSON *r, pl_msg_t *m)
{
    static const char *const f[] = { "id", "ok", "err", "data" };
    if (!only_fields(r, f, 4) || !cJSON_IsBool(get(r, "ok"))) {
        return PL_E_BAD_REQUEST;
    }
    const cJSON *id = get(r, "id");
    if (!cJSON_IsString(id) || strlen(id->valuestring) > PL_ID_MAX) {
        return PL_E_BAD_REQUEST;
    }
    m->kind = PL_MSG_RESPONSE;
    strcpy(m->u.resp.id, id->valuestring);
    m->u.resp.ok = cJSON_IsTrue(get(r, "ok"));
    const cJSON *e = get(r, "err");
    if (e && !str_into(e, m->u.resp.err, sizeof(m->u.resp.err), 1)) {
        return PL_E_BAD_REQUEST;
    }
    /* The response is not signed: whoever answers on the socket chose these bytes. The agent only ever sends an error code
     * ([A-Z_]{1,32}, section 9); anything else is rejected so no control characters / escapes / cut UTF-8 reach the log or the API. */
    for (const char *q = m->u.resp.err; *q; q++) {
        if (!((*q >= 'A' && *q <= 'Z') || *q == '_')) {
            return PL_E_BAD_REQUEST;
        }
    }
    const cJSON *d = get(r, "data");
    if (d && !cJSON_IsObject(d)) {
        return PL_E_BAD_REQUEST;
    }
    if (d) {
        const cJSON *pk = get(d, "pk"), *cf = get(d, "confirm");
        uint8_t tmp[35];
        if (pk) {
            if (!cJSON_IsString(pk) || pl_b64_decode(pk->valuestring, strlen(pk->valuestring), tmp, sizeof(tmp)) != 32) {
                return PL_E_BAD_REQUEST;
            }
            memcpy(m->u.resp.pk, tmp, 32);
            m->u.resp.has_pk = true;
        }
        if (cf) {
            if (!cJSON_IsString(cf) || pl_b64_decode(cf->valuestring, strlen(cf->valuestring), tmp, sizeof(tmp)) != 32) {
                return PL_E_BAD_REQUEST;
            }
            memcpy(m->u.resp.confirm, tmp, 32);
            m->u.resp.has_confirm = true;
        }
        const cJSON *a = get(d, "agent_id"), *nm = get(d, "name");
        if ((a && !str_into(a, m->u.resp.agent_id, sizeof(m->u.resp.agent_id), 0)) ||
            (nm && !str_into(nm, m->u.resp.agent_name, sizeof(m->u.resp.agent_name), 0))) {
            return PL_E_BAD_REQUEST;
        }
    }
    return PL_OK;
}

static pl_err_t parse_ui(const cJSON *r, pl_msg_t *m)
{
    static const char *const f[] = { "event", "n", "seq", "target", "label", "fg", "bg", "image", "ts", "mac" };
    uint64_t seq, ts, n;
    pl_err_t err = PL_E_BAD_REQUEST;
    if (!only_fields(r, f, 10) || !num_u(get(r, "n"), UINT64_MAX, &n) || !num_u(get(r, "seq"), 0xffffffffu, &seq) || !num_u(get(r, "ts"), UINT64_MAX, &ts) ||
        !mac_into(get(r, "mac"), m->mac)) {
        return PL_E_BAD_REQUEST;
    }
    m->kind = PL_MSG_UI;
    m->ts = ts;
    m->n = n;
    m->u.ui.seq = (uint32_t)seq;
    if (!target_from(get(r, "target"), &m->u.ui.target, &err)) {
        return err;
    }
    const cJSON *l = get(r, "label");
    if (l) {
        if (!cJSON_IsString(l) || strlen(l->valuestring) > PL_LABEL_MAX) {
            return PL_E_BAD_REQUEST;
        }
        m->u.ui.has_label = true;
        strcpy(m->u.ui.label, l->valuestring);
    }
    const cJSON *fg = get(r, "fg"), *bg = get(r, "bg");
    if ((fg && (!cJSON_IsString(fg) || !pl_color_parse(fg->valuestring, m->u.ui.fg))) ||
        (bg && (!cJSON_IsString(bg) || !pl_color_parse(bg->valuestring, m->u.ui.bg)))) {
        return PL_E_BAD_REQUEST;
    }
    m->u.ui.has_fg = fg != NULL;
    m->u.ui.has_bg = bg != NULL;
    const cJSON *im = get(r, "image");
    if (im) {
        static const char *const fi[] = { "format", "w", "h", "size", "sha256" };
        uint64_t w, h, sz;
        const cJSON *sh = get(im, "sha256");
        if (!cJSON_IsObject(im) || !only_fields(im, fi, 5) || !str_into(get(im, "format"), m->u.ui.format, sizeof(m->u.ui.format), 1) ||
            !num_u(get(im, "w"), 0xffffffffu, &w) || !num_u(get(im, "h"), 0xffffffffu, &h) || !num_u(get(im, "size"), 0xffffffffu, &sz) ||
            !cJSON_IsString(sh) || !pl_unhex(sh->valuestring, strlen(sh->valuestring), m->u.ui.sha256, 32)) {
            return PL_E_BAD_REQUEST;
        }
        m->u.ui.has_image = true;
        m->u.ui.w = (uint32_t)w;
        m->u.ui.h = (uint32_t)h;
        m->u.ui.size = (uint32_t)sz;
    }
    return PL_OK;
}

static pl_err_t parse_chunk(const cJSON *r, pl_msg_t *m, uint8_t *buf, size_t cap)
{
    static const char *const f[] = { "event", "n", "seq", "offset", "data", "last", "ts", "mac" };
    uint64_t seq, off, ts, n;
    const cJSON *d = get(r, "data");
    if (!only_fields(r, f, 8) || !num_u(get(r, "n"), UINT64_MAX, &n) || !num_u(get(r, "seq"), 0xffffffffu, &seq) || !num_u(get(r, "offset"), 0xffffffffu, &off) ||
        !num_u(get(r, "ts"), UINT64_MAX, &ts) || !cJSON_IsBool(get(r, "last")) || !cJSON_IsString(d) || !mac_into(get(r, "mac"), m->mac)) {
        return PL_E_BAD_REQUEST;
    }
    size_t dl = strlen(d->valuestring);
    if (cap < PL_CHUNK_MAX + 3) {
        return PL_E_INTERNAL;
    }
    if (dl > 4 * ((PL_CHUNK_MAX + 2) / 3)) {
        return PL_E_UI_SEQ;   /* more than 2048 raw bytes (§10.3) */
    }
    int dn = pl_b64_decode(d->valuestring, dl, buf, cap);
    if (dn < 0) {
        return PL_E_BAD_REQUEST;
    }
    if (dn > PL_CHUNK_MAX) {
        return PL_E_UI_SEQ;
    }
    m->kind = PL_MSG_UI_CHUNK;
    m->ts = ts;
    m->n = n;
    m->u.chunk.seq = (uint32_t)seq;
    m->u.chunk.offset = (uint32_t)off;
    m->u.chunk.len = (size_t)dn;
    m->u.chunk.last = cJSON_IsTrue(get(r, "last"));
    return PL_OK;
}

pl_err_t pl_msg_parse(const char *text, size_t len, pl_msg_t *out, uint8_t *chunk_buf, size_t chunk_cap)
{
    memset(out, 0, sizeof(*out));
    if (len > PL_MAX_MSG) {
        return PL_E_TOO_LARGE;
    }
    if (len == 0 || memchr(text, 0, len) || !depth_ok(text, len, 6)) {
        return PL_E_BAD_REQUEST;
    }
    cJSON *r = cJSON_ParseWithLength(text, len);
    pl_err_t err = PL_E_BAD_REQUEST;
    if (!r || !cJSON_IsObject(r)) {
        cJSON_Delete(r);
        return PL_E_BAD_REQUEST;
    }
    const cJSON *ev = get(r, "event");
    if (!ev) {
        err = parse_response(r, out);
    } else if (!cJSON_IsString(ev)) {
        err = PL_E_BAD_REQUEST;
    } else if (strcmp(ev->valuestring, "state") == 0) {
        static const char *const f[] = { "event", "n", "key", "value", "ts", "mac" };
        uint64_t ts, n;
        if (only_fields(r, f, 6) && num_u(get(r, "n"), UINT64_MAX, &n) && num_u(get(r, "ts"), UINT64_MAX, &ts) && mac_into(get(r, "mac"), out->mac) &&
            str_into(get(r, "key"), out->u.state.key, sizeof(out->u.state.key), 1) &&
            str_into(get(r, "value"), out->u.state.value, sizeof(out->u.state.value), 0)) {
            out->kind = PL_MSG_STATE;
            out->ts = ts;
            out->n = n;
            err = PL_OK;
        }
    } else if (strcmp(ev->valuestring, "ui") == 0) {
        err = parse_ui(r, out);
    } else if (strcmp(ev->valuestring, "ui_chunk") == 0) {
        err = parse_chunk(r, out, chunk_buf, chunk_cap);
    } else if (strcmp(ev->valuestring, "ui_clear") == 0) {
        static const char *const f[] = { "event", "n", "target", "ts", "mac" };
        uint64_t ts, n;
        if (!only_fields(r, f, 5) || !num_u(get(r, "n"), UINT64_MAX, &n) || !num_u(get(r, "ts"), UINT64_MAX, &ts) || !mac_into(get(r, "mac"), out->mac)) {
            err = PL_E_BAD_REQUEST;
        } else if (target_from(get(r, "target"), &out->u.clear.target, &err)) {
            out->kind = PL_MSG_UI_CLEAR;
            out->ts = ts;
            out->n = n;
            err = PL_OK;
        }
    } else {
        out->kind = PL_MSG_UNKNOWN_EVENT;
        err = PL_OK;
    }
    cJSON_Delete(r);
    return err;
}

/* ------------------------------------------------------------------ MAC verification of events */

static void put_target(pl_w_t *w, const pl_target_t *t)
{
    pl_w_lps(w, t->is_knob ? "knob" : "key");
    pl_w_u32(w, t->id);
}

bool pl_msg_verify(const pl_msg_t *m, const uint8_t token[PL_TOKEN_LEN], const uint8_t cnonce[PL_NONCE_LEN],
                   const uint8_t *chunk_data, uint8_t *scratch, size_t scratch_cap)
{
    pl_w_t w;
    pl_w_init(&w, scratch, scratch_cap);
    switch (m->kind) {
    case PL_MSG_STATE:
        pl_w_lps(&w, "ldp-agent/v1/event");
        pl_w_bytes(&w, cnonce, PL_NONCE_LEN);
        pl_w_u64(&w, m->n);
        pl_w_lps(&w, "state");
        pl_w_lps(&w, m->u.state.key);
        pl_w_lps(&w, m->u.state.value);
        pl_w_u64(&w, m->ts);
        break;
    case PL_MSG_UI:
        pl_w_lps(&w, "ldp-agent/v1/ui");
        pl_w_bytes(&w, cnonce, PL_NONCE_LEN);
        pl_w_u64(&w, m->n);
        pl_w_u64(&w, m->ts);
        pl_w_u32(&w, m->u.ui.seq);
        put_target(&w, &m->u.ui.target);
        pl_w_u8(&w, m->u.ui.has_label);
        if (m->u.ui.has_label) {
            pl_w_lps(&w, m->u.ui.label);
        }
        pl_w_u8(&w, m->u.ui.has_fg);
        if (m->u.ui.has_fg) {
            pl_w_bytes(&w, m->u.ui.fg, 3);
        }
        pl_w_u8(&w, m->u.ui.has_bg);
        if (m->u.ui.has_bg) {
            pl_w_bytes(&w, m->u.ui.bg, 3);
        }
        pl_w_u8(&w, m->u.ui.has_image);
        if (m->u.ui.has_image) {
            pl_w_lps(&w, m->u.ui.format);
            pl_w_u32(&w, m->u.ui.w);
            pl_w_u32(&w, m->u.ui.h);
            pl_w_u32(&w, m->u.ui.size);
            pl_w_bytes(&w, m->u.ui.sha256, 32);
        }
        break;
    case PL_MSG_UI_CHUNK:
        pl_w_lps(&w, "ldp-agent/v1/ui_chunk");
        pl_w_bytes(&w, cnonce, PL_NONCE_LEN);
        pl_w_u64(&w, m->n);
        pl_w_u64(&w, m->ts);
        pl_w_u32(&w, m->u.chunk.seq);
        pl_w_u32(&w, m->u.chunk.offset);
        pl_w_lp(&w, chunk_data, m->u.chunk.len);
        pl_w_u8(&w, m->u.chunk.last);
        break;
    case PL_MSG_UI_CLEAR:
        pl_w_lps(&w, "ldp-agent/v1/ui_clear");
        pl_w_bytes(&w, cnonce, PL_NONCE_LEN);
        pl_w_u64(&w, m->n);
        pl_w_u64(&w, m->ts);
        put_target(&w, &m->u.clear.target);
        break;
    default:
        return false;
    }
    if (w.over) {
        return false;
    }
    uint8_t mac[PL_MAC_LEN];
    if (!pl_hmac_sha256(token, PL_TOKEN_LEN, scratch, w.len, mac)) {
        pl_wipe(mac, sizeof(mac));
        return false;                   /* backend failure: reject without comparing */
    }
    bool ok = pl_ct_eq(mac, m->mac, PL_MAC_LEN);
    pl_wipe(mac, sizeof(mac));
    return ok;
}

bool pl_target_valid(const pl_target_t *t)
{
    return t->id < (t->is_knob ? PL_KNOB_COUNT : PL_KEY_COUNT);
}

bool pl_ts_ok(uint64_t ts, uint64_t now_ms)
{
    uint64_t d = ts > now_ms ? ts - now_ms : now_ms - ts;
    return d <= PL_MAX_SKEW_MS;
}

/* ------------------------------------------------------------------ argument validation */

/* docs/PC_AGENT_PROTOCOL.md section 6: the named keys (case-insensitive) or exactly one non-control character ("m", "/", "=", "-"). */
static bool hotkey_name_ok(const char *s)
{
    static const char *const names[] = {
        "ctrl", "alt", "shift", "meta", "control", "option", "opt", "cmd", "command", "win", "super",
        "enter", "esc", "tab", "space", "backspace", "delete", "home", "end", "pageup", "pagedown", "up", "down", "left", "right",
    };
    size_t l = strlen(s);
    if (l == 0) {
        return false;
    }
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcasecmp(s, names[i]) == 0) {
            return true;
        }
    }
    if ((s[0] == 'f' || s[0] == 'F') && l <= 3 && s[1] >= '1' && s[1] <= '9' && (l == 2 || (l == 3 && s[1] == '1' && s[2] >= '0' && s[2] <= '2'))) {
        return true;                 /* f1 .. f12 */
    }
    if (!pl_utf8_valid(s, l)) {
        return false;
    }
    /* exactly one code point: a lead byte plus its continuation bytes, nothing after */
    size_t cl = (unsigned char)s[0] < 0x80 ? 1 : (unsigned char)s[0] >= 0xf0 ? 4 : (unsigned char)s[0] >= 0xe0 ? 3 : 2;
    if (cl != l) {
        return false;
    }
    unsigned char c = (unsigned char)s[0];
    if (c < 0x20 || c == 0x7f) {
        return false;
    }
    return !(c == 0xc2 && (unsigned char)s[1] >= 0x80 && (unsigned char)s[1] <= 0x9f);   /* C1 controls */
}

bool pl_valid_hotkey(const char *const *keys, size_t n)
{
    if (!keys || n < 1 || n > 6) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!keys[i] || !hotkey_name_ok(keys[i])) {
            return false;
        }
    }
    return true;
}

bool pl_valid_text(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    return n >= 1 && n <= 2048 && pl_utf8_valid(s, n);
}

bool pl_valid_launch(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n < 1 || n > 1024 || !pl_utf8_valid(s, n)) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f || (c == 0xc2 && i + 1 < n && (unsigned char)s[i + 1] >= 0x80 && (unsigned char)s[i + 1] <= 0x9f)) {
            return false;
        }
    }
    return true;
}

bool pl_valid_media(const char *s)
{
    static const char *const ok[] = { "play_pause", "next", "prev", "vol_up", "vol_down", "mute" };
    for (size_t i = 0; s && i < sizeof(ok) / sizeof(ok[0]); i++) {
        if (strcmp(s, ok[i]) == 0) {
            return true;
        }
    }
    return false;
}

int pl_volume(const char *value)
{
    const size_t n = strlen(value);
    if (n < 1 || n > 3 || strspn(value, "0123456789") != n || (n > 1 && value[0] == '0')) {
        return -1;
    }
    const int v = atoi(value);
    return v <= 100 ? v : -1;
}

static bool is_volume_step(const cJSON *a)
{
    const char *type = cJSON_GetStringValue(get(a, "type")), *cmd = cJSON_GetStringValue(get(a, "cmd")), *act = cJSON_GetStringValue(get(a, "action"));
    return type && cmd && act && !strcmp(type, "pc") && !strcmp(cmd, "media") && (!strcmp(act, "vol_up") || !strcmp(act, "vol_down"));
}

bool pl_turns_volume(const cJSON *cw, const cJSON *ccw)
{
    return is_volume_step(cw) || is_volume_step(ccw);
}

bool pl_valid_run_id(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n < 1 || n > 64) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool pl_valid_dev_id(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n < 1 || n > PL_ID_MAX) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == ':' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool pl_pair_derive(pl_pairkeys_t *k, const uint8_t sk_d[32], const uint8_t pk_d[32], const uint8_t pk_a[32], const char *code,
                    const char *dev)
{
    uint8_t shared[32], info[16 + PL_ID_MAX], tr[256];
    static const char label[] = "ldp-pair-v1";
    if (!pl_valid_dev_id(dev) || !code || strlen(code) != 6) {
        return false;
    }
    if (!pl_x25519(shared, sk_d, pk_a)) {
        pl_wipe(shared, sizeof(shared));
        return false;
    }
    size_t il = sizeof(label) - 1;
    memcpy(info, label, il);
    memcpy(info + il, dev, strlen(dev));
    il += strlen(dev);
    bool hk = pl_hkdf_sha256(shared, 32, (const uint8_t *)code, 6, info, il, k->token, PL_TOKEN_LEN);
    pl_wipe(shared, sizeof(shared));
    if (!hk) {
        pl_wipe(k, sizeof(*k));
        return false;
    }
    /* "confirm-xxxxx" || lp("ldp-pair-v1") || lp(dev) || pk_d || pk_a */
    static const char ca[] = "confirm-agent", cd[] = "confirm-device";
    pl_w_t w;
    pl_w_init(&w, tr, sizeof(tr));
    pl_w_bytes(&w, ca, sizeof(ca) - 1);
    pl_w_lps(&w, label);
    pl_w_lps(&w, dev);
    pl_w_bytes(&w, pk_d, 32);
    pl_w_bytes(&w, pk_a, 32);
    if (w.over) {
        return false;
    }
    if (w.over || !pl_hmac_sha256(k->token, PL_TOKEN_LEN, tr, w.len, k->confirm_agent)) {
        pl_wipe(k, sizeof(*k));
        pl_wipe(tr, sizeof(tr));
        return false;
    }
    pl_w_init(&w, tr, sizeof(tr));
    pl_w_bytes(&w, cd, sizeof(cd) - 1);
    pl_w_lps(&w, label);
    pl_w_lps(&w, dev);
    pl_w_bytes(&w, pk_d, 32);
    pl_w_bytes(&w, pk_a, 32);
    bool ok = !w.over && pl_hmac_sha256(k->token, PL_TOKEN_LEN, tr, w.len, k->confirm_device);
    pl_wipe(tr, sizeof(tr));
    if (!ok) {
        pl_wipe(k, sizeof(*k));
    }
    return ok;
}

bool pl_request_fits(const char *cmd, const pl_arg_t *args, size_t nargs)
{
    /* what the device really sends: dev "ld-" + 12 hex, an id up to "c4294967295", a 13 digit timestamp and a MAC */
    char *out = malloc(PL_MAX_MSG + 1);
    uint8_t *scratch = malloc(PL_CANON_MAX);
    bool ok = false;
    if (out && scratch) {
        static const uint8_t token[PL_TOKEN_LEN] = { 0 }, nonce[PL_NONCE_LEN] = { 0 };
        size_t n = 0;
        ok = pl_build_request(out, PL_MAX_MSG + 1, &n, scratch, PL_CANON_MAX, token, "ld-0123456789ab", "c4294967295", 9999999999999ull,
                              nonce, cmd, args, nargs) == PL_OK;
    }
    free(out);
    free(scratch);
    return ok;
}
