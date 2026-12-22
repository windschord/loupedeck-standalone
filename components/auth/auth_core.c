#include "auth_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ primitives */

void auth_wipe(void *p, size_t n)
{
    volatile uint8_t *v = p;
    while (n--) {
        *v++ = 0;
    }
}

bool auth_ct_equal(const void *a, const void *b, size_t n)
{
    const volatile uint8_t *x = a, *y = b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) {
        d |= (uint8_t)(x[i] ^ y[i]);
    }
    return d == 0;
}

size_t auth_hex_encode(const uint8_t *in, size_t n, char *out, size_t cap)
{
    static const char hx[] = "0123456789abcdef";
    if (cap < 2 * n + 1) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = hx[in[i] >> 4];
        out[2 * i + 1] = hx[in[i] & 15];
    }
    out[2 * n] = 0;
    return 2 * n;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

bool auth_hex_decode(const char *hex, size_t hex_len, uint8_t *out, size_t n)
{
    if (hex_len != 2 * n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        int h = hexval(hex[2 * i]), l = hexval(hex[2 * i + 1]);
        if (h < 0 || l < 0) {
            return false;
        }
        out[i] = (uint8_t)(h << 4 | l);
    }
    return true;
}

bool auth_utf8_valid(const char *s, size_t n)
{
    const uint8_t *p = (const uint8_t *)s;
    size_t i = 0;
    while (i < n) {
        uint8_t c = p[i];
        size_t k;
        uint32_t cp;
        if (c < 0x80) {
            i++;
            continue;
        } else if (c >= 0xC2 && c <= 0xDF) {
            k = 1; cp = c & 0x1F;
        } else if (c >= 0xE0 && c <= 0xEF) {
            k = 2; cp = c & 0x0F;
        } else if (c >= 0xF0 && c <= 0xF4) {
            k = 3; cp = c & 0x07;
        } else {
            return false;
        }
        if (i + k >= n) {
            return false;   /* truncated sequence */
        }
        for (size_t j = 1; j <= k; j++) {
            if ((p[i + j] & 0xC0) != 0x80) {
                return false;
            }
            cp = (cp << 6) | (p[i + j] & 0x3F);
        }
        if ((k == 2 && cp < 0x800) || (k == 3 && cp < 0x10000) || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            return false;
        }
        i += k + 1;
    }
    return true;
}

/* ------------------------------------------------------------------ state / password */

auth_err_t auth_crypto_selftest(void)
{
    static const char kat1[] = "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc"
                               "49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783";
    static const char kat2[] = "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43";
    uint8_t out[64], want[64];
    auth_err_t r = AUTH_E_SELFTEST;
    if (auth_pbkdf2_sha256((const uint8_t *)"passwd", 6, (const uint8_t *)"salt", 4, 1, out, 64) != 0 ||
        !auth_hex_decode(kat1, 128, want, 64) || !auth_ct_equal(out, want, 64)) {
        goto done;
    }
    if (auth_pbkdf2_sha256((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 2, out, 32) != 0 ||
        !auth_hex_decode(kat2, 64, want, 32) || !auth_ct_equal(out, want, 32)) {
        goto done;
    }
    r = AUTH_OK;
done:
    auth_wipe(out, sizeof(out));
    auth_wipe(want, sizeof(want));
    return r;
}

void auth_init(auth_t *a)
{
    memset(a, 0, sizeof(*a));
    a->kind = AUTH_UNSET;
    a->next_token_id = 1;
}

auth_err_t auth_password_check(const char *pw, size_t len)
{
    if (!pw) {
        return AUTH_E_ARG;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)pw[i];
        if (c < 0x21 || c > 0x7E) {
            return AUTH_E_PW_CHARS;   /* space, control, non-ASCII (e.g. Japanese) */
        }
    }
    if (len < AUTH_PW_MIN_LEN) {
        return AUTH_E_PW_SHORT;
    }
    if (len > AUTH_PW_MAX_LEN) {
        return AUTH_E_PW_LONG;
    }
    return AUTH_OK;
}

auth_err_t auth_set_password(auth_t *a, const char *pw, size_t len, uint32_t iterations)
{
    auth_err_t e = auth_password_check(pw, len);
    if (e != AUTH_OK) {
        return e;
    }
    if (iterations < AUTH_PBKDF2_ITER_MIN || iterations > AUTH_PBKDF2_ITER_MAX) {
        return AUTH_E_ARG;
    }
    auth_pw_rec_t rec;
    rec.iterations = iterations;
    if (auth_random(rec.salt, sizeof(rec.salt)) != 0) {
        return AUTH_E_CRYPTO;
    }
    if (auth_pbkdf2_sha256((const uint8_t *)pw, len, rec.salt, sizeof(rec.salt), iterations, rec.hash, sizeof(rec.hash)) != 0) {
        auth_wipe(&rec, sizeof(rec));
        return AUTH_E_CRYPTO;
    }
    a->pw = rec;
    a->kind = AUTH_SET;
    auth_wipe(a->setup_code, sizeof(a->setup_code));
    a->setup_code_valid = false;
    a->setup_fails = 0;
    auth_sessions_clear(a);
    return AUTH_OK;
}

bool auth_verify_password(const auth_t *a, const char *pw, size_t len)
{
    if (a->kind != AUTH_SET || !pw || len == 0 || len > AUTH_PW_MAX_LEN) {
        return false;
    }
    uint8_t h[AUTH_HASH_LEN];
    if (auth_pbkdf2_sha256((const uint8_t *)pw, len, a->pw.salt, sizeof(a->pw.salt), a->pw.iterations, h, sizeof(h)) != 0) {
        return false;
    }
    bool ok = auth_ct_equal(h, a->pw.hash, sizeof(h));
    auth_wipe(h, sizeof(h));
    return ok;
}

bool auth_needs_rehash(const auth_t *a)
{
    return a->kind == AUTH_SET && a->pw.iterations < AUTH_PBKDF2_ITERATIONS;
}

void auth_reset_password(auth_t *a)
{
    if (a->kind == AUTH_CORRUPT) {
        auth_init(a);   /* nothing readable to keep */
    } else {
        memset(&a->pw, 0, sizeof(a->pw));
        a->kind = AUTH_UNSET;
        auth_sessions_clear(a);
        memset(a->bo_ip, 0, sizeof(a->bo_ip));
        memset(&a->bo_global, 0, sizeof(a->bo_global));
    }
    memset(a->trusted_ip, 0, sizeof(a->trusted_ip));
    a->trusted_next = 0;
    a->ops_open = false;    /* whoever sets the next password starts from the default */
    a->setup_fails_total = 0;
    a->setup_locked = false;
    auth_setup_code_regen(a);   /* a fresh owner-verification code for the next initial setup */
}

/* ------------------------------------------------------------------ setup code */

auth_err_t auth_setup_code_regen(auth_t *a)
{
    a->setup_code_valid = false;
    a->setup_fails = 0;
    auth_wipe(a->setup_code, sizeof(a->setup_code));
    if (a->kind != AUTH_UNSET) {
        return AUTH_E_STATE;
    }
    for (int i = 0; i < AUTH_SETUP_CODE_LEN;) {
        uint8_t r[16];
        if (auth_random(r, sizeof(r)) != 0) {
            auth_wipe(a->setup_code, sizeof(a->setup_code));
            return AUTH_E_CRYPTO;
        }
        for (size_t k = 0; k < sizeof(r) && i < AUTH_SETUP_CODE_LEN; k++) {
            if (r[k] < 250) {   /* rejection sampling: no modulo bias */
                a->setup_code[i++] = (char)('0' + r[k] % 10);
            }
        }
        auth_wipe(r, sizeof(r));
    }
    a->setup_code[AUTH_SETUP_CODE_LEN] = 0;
    a->setup_code_valid = true;
    return AUTH_OK;
}

auth_err_t auth_setup_code_ensure(auth_t *a)
{
    if (a->kind != AUTH_UNSET) {
        return AUTH_E_STATE;
    }
    if (a->setup_locked) {
        return AUTH_OK;   /* stays closed until the physical button */
    }
    return a->setup_code_valid ? AUTH_OK : auth_setup_code_regen(a);
}

bool auth_setup_is_locked(const auth_t *a)
{
    return a->kind == AUTH_UNSET && a->setup_locked;
}

auth_err_t auth_setup_unlock(auth_t *a)
{
    if (a->kind != AUTH_UNSET) {
        return AUTH_E_STATE;
    }
    a->setup_fails_total = 0;
    a->setup_locked = false;
    return auth_setup_code_regen(a);
}

bool auth_setup_code_check(auth_t *a, const char *code, size_t len, bool *rotated)
{
    if (rotated) {
        *rotated = false;
    }
    if (a->kind != AUTH_UNSET || !a->setup_code_valid || a->setup_locked) {
        return false;
    }
    bool ok = code && len == AUTH_SETUP_CODE_LEN && auth_ct_equal(code, a->setup_code, AUTH_SETUP_CODE_LEN);
    if (ok) {
        return true;
    }
    if (++a->setup_fails_total >= AUTH_SETUP_CODE_MAX_FAILS) {
        a->setup_locked = true;   /* cumulative cap: no code at all until the physical button (auth_setup_unlock) */
        a->setup_code_valid = false;
        a->setup_fails = 0;
        auth_wipe(a->setup_code, sizeof(a->setup_code));
        if (rotated) {
            *rotated = true;   /* the screen changes (SETUP LOCKED) */
        }
    } else if (++a->setup_fails >= AUTH_SETUP_CODE_TRIES) {
        auth_setup_code_regen(a);
        if (rotated) {
            *rotated = true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------ persistence */

#define AUTH_MAGIC "LDAUTH 1\n"

size_t auth_serialize(const auth_t *a, char *out, size_t cap)
{
    size_t n = 0;
    char hx1[2 * AUTH_SALT_LEN + 1], hx2[2 * AUTH_HASH_LEN + 1], nm[2 * AUTH_TOKEN_NAME_MAX + 1];
#define PUT(...) do { int w_ = snprintf(out + n, cap - n, __VA_ARGS__); if (w_ < 0 || (size_t)w_ >= cap - n) return 0; n += (size_t)w_; } while (0)
    if (cap < 2) {
        return 0;
    }
    PUT(AUTH_MAGIC);
    if (a->kind == AUTH_SET) {
        auth_hex_encode(a->pw.salt, sizeof(a->pw.salt), hx1, sizeof(hx1));
        auth_hex_encode(a->pw.hash, sizeof(a->pw.hash), hx2, sizeof(hx2));
        PUT("pw %u %s %s\n", (unsigned)a->pw.iterations, hx1, hx2);
    }
    PUT("nid %u\n", (unsigned)a->next_token_id);
    for (int i = 0; i < AUTH_MAX_TOKENS; i++) {
        const auth_token_t *t = &a->tokens[i];
        if (!t->used) {
            continue;
        }
        auth_hex_encode((const uint8_t *)t->name, strlen(t->name), nm, sizeof(nm));
        auth_hex_encode(t->hash, sizeof(t->hash), hx2, sizeof(hx2));
        PUT("tok %u %u %s %s\n", (unsigned)t->id, (unsigned)t->created, nm, hx2);
    }
    uint8_t sum[AUTH_HASH_LEN];
    auth_sha256((const uint8_t *)out, n, sum);
    auth_hex_encode(sum, sizeof(sum), hx2, sizeof(hx2));
    PUT("sum %s\n", hx2);
#undef PUT
    return n;
}

/* strict unsigned decimal: digits only, no sign/space, fits uint32 */
static bool parse_u32(const char *s, size_t n, uint32_t *out)
{
    if (n == 0 || n > 10) {
        return false;
    }
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10 + (uint64_t)(s[i] - '0');
    }
    if (v > 0xFFFFFFFFull) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

/* split a line into at most max space-separated fields; returns the count (or -1 if more) */
static int split_fields(const char *line, size_t len, const char **f, size_t *fl, int max)
{
    int n = 0;
    size_t i = 0;
    while (i <= len) {
        size_t j = i;
        while (j < len && line[j] != ' ') {
            j++;
        }
        if (n == max) {
            return -1;
        }
        f[n] = line + i;
        fl[n] = j - i;
        n++;
        i = j + 1;
    }
    return n;
}

auth_err_t auth_parse(auth_t *a, const char *text, size_t len)
{
    if (!text || len > AUTH_FILE_MAX || len < strlen(AUTH_MAGIC) || memcmp(text, AUTH_MAGIC, strlen(AUTH_MAGIC)) != 0) {
        return AUTH_E_FORMAT;
    }
    auth_t tmp;
    auth_init(&tmp);
    size_t pos = strlen(AUTH_MAGIC);
    bool have_pw = false, have_nid = false, have_sum = false;
    while (pos < len) {
        const char *nl = memchr(text + pos, '\n', len - pos);
        if (!nl) {
            return AUTH_E_FORMAT;   /* unterminated line */
        }
        size_t ll = (size_t)(nl - (text + pos));
        const char *line = text + pos;
        if (have_sum) {
            return AUTH_E_FORMAT;   /* data after the checksum */
        }
        const char *f[5];
        size_t fl[5];
        int nf = split_fields(line, ll, f, fl, 5);
        if (nf < 1) {
            return AUTH_E_FORMAT;
        }
        if (fl[0] == 2 && !memcmp(f[0], "pw", 2)) {
            uint32_t it;
            if (have_pw || have_nid || nf != 4 || !parse_u32(f[1], fl[1], &it) || it < AUTH_PBKDF2_ITER_MIN ||
                it > AUTH_PBKDF2_ITER_MAX || !auth_hex_decode(f[2], fl[2], tmp.pw.salt, AUTH_SALT_LEN) ||
                !auth_hex_decode(f[3], fl[3], tmp.pw.hash, AUTH_HASH_LEN)) {
                return AUTH_E_FORMAT;
            }
            tmp.pw.iterations = it;
            have_pw = true;
        } else if (fl[0] == 3 && !memcmp(f[0], "nid", 3)) {
            if (have_nid || nf != 2 || !parse_u32(f[1], fl[1], &tmp.next_token_id) || tmp.next_token_id == 0) {
                return AUTH_E_FORMAT;
            }
            have_nid = true;
        } else if (fl[0] == 3 && !memcmp(f[0], "tok", 3)) {
            uint32_t id, created;
            char name[AUTH_TOKEN_NAME_MAX + 1];
            if (!have_nid || nf != 5 || !parse_u32(f[1], fl[1], &id) || id == 0 || !parse_u32(f[2], fl[2], &created) ||
                fl[3] == 0 || fl[3] > 2 * AUTH_TOKEN_NAME_MAX || (fl[3] & 1)) {
                return AUTH_E_FORMAT;
            }
            if (!auth_hex_decode(f[3], fl[3], (uint8_t *)name, fl[3] / 2)) {
                return AUTH_E_FORMAT;
            }
            name[fl[3] / 2] = 0;
            if (auth_token_name_check(name, fl[3] / 2) != AUTH_OK) {
                return AUTH_E_FORMAT;
            }
            int slot = -1;
            for (int i = 0; i < AUTH_MAX_TOKENS; i++) {
                if (tmp.tokens[i].used && tmp.tokens[i].id == id) {
                    return AUTH_E_FORMAT;   /* duplicate id */
                }
                if (!tmp.tokens[i].used && slot < 0) {
                    slot = i;
                }
            }
            if (slot < 0 || id >= tmp.next_token_id) {
                return AUTH_E_FORMAT;
            }
            auth_token_t *t = &tmp.tokens[slot];
            t->used = true;
            t->id = id;
            t->created = created;
            memcpy(t->name, name, fl[3] / 2 + 1);
            if (!auth_hex_decode(f[4], fl[4], t->hash, AUTH_HASH_LEN)) {
                return AUTH_E_FORMAT;
            }
        } else if (fl[0] == 3 && !memcmp(f[0], "sum", 3)) {
            uint8_t want[AUTH_HASH_LEN], got[AUTH_HASH_LEN];
            if (nf != 2 || !auth_hex_decode(f[1], fl[1], want, sizeof(want))) {
                return AUTH_E_FORMAT;
            }
            auth_sha256((const uint8_t *)text, pos, got);
            if (!auth_ct_equal(want, got, sizeof(got))) {
                return AUTH_E_CHECKSUM;
            }
            have_sum = true;
        } else {
            return AUTH_E_FORMAT;
        }
        pos += ll + 1;
    }
    if (!have_sum || !have_nid) {
        return AUTH_E_FORMAT;
    }
    tmp.kind = have_pw ? AUTH_SET : AUTH_UNSET;
    *a = tmp;
    auth_wipe(&tmp, sizeof(tmp));
    return AUTH_OK;
}

/* ------------------------------------------------------------------ sessions */

static bool session_alive(const auth_session_t *s, uint64_t now)
{
    return s->used && now >= s->last_ms && now - s->last_ms <= AUTH_SESSION_IDLE_MS && now - s->created_ms <= AUTH_SESSION_MAX_MS;
}

auth_err_t auth_session_create(auth_t *a, uint64_t now_ms, char out_id[AUTH_SESSION_ID_LEN + 1])
{
    uint8_t raw[32];
    if (auth_random(raw, sizeof(raw)) != 0) {
        return AUTH_E_CRYPTO;
    }
    int slot = -1;
    for (int i = 0; i < AUTH_MAX_SESSIONS; i++) {
        if (!session_alive(&a->sessions[i], now_ms)) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {   /* table full of live sessions: evict the least recently used */
        slot = 0;
        for (int i = 1; i < AUTH_MAX_SESSIONS; i++) {
            if (a->sessions[i].last_ms < a->sessions[slot].last_ms) {
                slot = i;
            }
        }
    }
    auth_hex_encode(raw, sizeof(raw), out_id, AUTH_SESSION_ID_LEN + 1);
    auth_wipe(raw, sizeof(raw));
    auth_session_t *s = &a->sessions[slot];
    s->used = true;
    auth_sha256((const uint8_t *)out_id, AUTH_SESSION_ID_LEN, s->id_hash);
    s->created_ms = s->last_ms = now_ms;
    return AUTH_OK;
}

/* index of the live session matching id (scans every slot: no early exit on the secret-dependent compare) */
static int session_find(const auth_t *a, const char *id, size_t len, uint64_t now)
{
    if (!id || len != AUTH_SESSION_ID_LEN) {
        return -1;
    }
    uint8_t h[AUTH_HASH_LEN];
    auth_sha256((const uint8_t *)id, len, h);
    int found = -1;
    for (int i = 0; i < AUTH_MAX_SESSIONS; i++) {
        bool eq = auth_ct_equal(h, a->sessions[i].id_hash, sizeof(h));
        if (eq && session_alive(&a->sessions[i], now)) {
            found = i;
        }
    }
    return found;
}

bool auth_session_check(auth_t *a, const char *id, size_t len, uint64_t now_ms)
{
    if (a->kind != AUTH_SET) {
        return false;
    }
    int i = session_find(a, id, len, now_ms);
    if (i < 0) {
        return false;
    }
    a->sessions[i].last_ms = now_ms;
    return true;
}

void auth_session_destroy(auth_t *a, const char *id, size_t len)
{
    if (!id || len != AUTH_SESSION_ID_LEN) {
        return;
    }
    uint8_t h[AUTH_HASH_LEN];
    auth_sha256((const uint8_t *)id, len, h);
    for (int k = 0; k < AUTH_MAX_SESSIONS; k++) {
        if (a->sessions[k].used && auth_ct_equal(h, a->sessions[k].id_hash, sizeof(h))) {
            memset(&a->sessions[k], 0, sizeof(a->sessions[k]));
        }
    }
}

void auth_sessions_clear(auth_t *a)
{
    memset(a->sessions, 0, sizeof(a->sessions));
}

int auth_session_count(const auth_t *a, uint64_t now_ms)
{
    int n = 0;
    for (int i = 0; i < AUTH_MAX_SESSIONS; i++) {
        n += session_alive(&a->sessions[i], now_ms) ? 1 : 0;
    }
    return n;
}

/* ------------------------------------------------------------------ tokens */

auth_err_t auth_token_name_check(const char *name, size_t len)
{
    if (!name || len == 0 || len > AUTH_TOKEN_NAME_MAX || !auth_utf8_valid(name, len)) {
        return AUTH_E_NAME;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7F) {
            return AUTH_E_NAME;
        }
    }
    return AUTH_OK;
}

auth_err_t auth_token_create(auth_t *a, const char *name, size_t name_len, uint32_t now_unix,
                             char out_token[AUTH_TOKEN_STR_LEN + 1], uint32_t *out_id)
{
    if (auth_token_name_check(name, name_len) != AUTH_OK) {
        return AUTH_E_NAME;
    }
    int slot = -1;
    for (int i = 0; i < AUTH_MAX_TOKENS; i++) {
        if (!a->tokens[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return AUTH_E_FULL;
    }
    uint8_t raw[32];
    if (auth_random(raw, sizeof(raw)) != 0) {
        return AUTH_E_CRYPTO;
    }
    memcpy(out_token, AUTH_TOKEN_PREFIX, 4);
    auth_hex_encode(raw, sizeof(raw), out_token + 4, AUTH_TOKEN_STR_LEN + 1 - 4);
    auth_wipe(raw, sizeof(raw));
    auth_token_t *t = &a->tokens[slot];
    memset(t, 0, sizeof(*t));
    t->used = true;
    t->id = a->next_token_id++;
    memcpy(t->name, name, name_len);
    t->created = now_unix;
    auth_sha256((const uint8_t *)out_token, AUTH_TOKEN_STR_LEN, t->hash);
    if (out_id) {
        *out_id = t->id;
    }
    return AUTH_OK;
}

bool auth_token_check(auth_t *a, const char *tok, size_t len, uint32_t now_unix, uint32_t *out_id)
{
    if (!tok || len != AUTH_TOKEN_STR_LEN || memcmp(tok, AUTH_TOKEN_PREFIX, 4) != 0) {
        return false;
    }
    uint8_t h[AUTH_HASH_LEN];
    auth_sha256((const uint8_t *)tok, len, h);
    int found = -1;
    for (int i = 0; i < AUTH_MAX_TOKENS; i++) {
        if (auth_ct_equal(h, a->tokens[i].hash, sizeof(h)) && a->tokens[i].used) {
            found = i;
        }
    }
    if (found < 0) {
        return false;
    }
    a->tokens[found].last_used = now_unix;
    if (out_id) {
        *out_id = a->tokens[found].id;
    }
    return true;
}

auth_err_t auth_token_revoke(auth_t *a, uint32_t id)
{
    for (int i = 0; i < AUTH_MAX_TOKENS; i++) {
        if (a->tokens[i].used && a->tokens[i].id == id) {
            memset(&a->tokens[i], 0, sizeof(a->tokens[i]));
            return AUTH_OK;
        }
    }
    return AUTH_E_NOTFOUND;
}

int auth_token_count(const auth_t *a)
{
    int n = 0;
    for (int i = 0; i < AUTH_MAX_TOKENS; i++) {
        n += a->tokens[i].used ? 1 : 0;
    }
    return n;
}

/* ------------------------------------------------------------------ backoff */

uint32_t auth_backoff_delay_ms(uint32_t fails, uint32_t free_fails, uint32_t base_ms, uint32_t cap_ms)
{
    if (fails <= free_fails) {
        return 0;
    }
    uint32_t shift = fails - free_fails - 1;
    if (shift > 20) {
        shift = 20;
    }
    uint64_t d = (uint64_t)base_ms << shift;
    return d > cap_ms ? cap_ms : (uint32_t)d;
}

static uint32_t bo_remaining(const auth_bo_t *b, uint64_t now)
{
    if (!b->used || now >= b->until_ms) {
        return 0;
    }
    uint64_t r = b->until_ms - now;
    return r > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)r;
}

bool auth_ip_trusted(const auth_t *a, uint32_t ip)
{
    for (int i = 0; i < AUTH_TRUSTED_IPS; i++) {
        if (a->trusted_ip[i] != 0 && a->trusted_ip[i] == ip) {
            return true;
        }
    }
    return false;
}

uint32_t auth_login_wait_ms(const auth_t *a, uint32_t ip, uint64_t now_ms)
{
    /* The global wait exists against guessing from many addresses. An anonymous client can keep it raised forever, so
     * it must not also lock out the owner: an IP that has logged in since boot only gets its own per-IP wait. */
    uint32_t w = auth_ip_trusted(a, ip) ? 0 : bo_remaining(&a->bo_global, now_ms);
    for (int i = 0; i < AUTH_BO_IPS; i++) {
        if (a->bo_ip[i].used && a->bo_ip[i].ip == ip) {
            uint32_t r = bo_remaining(&a->bo_ip[i], now_ms);
            if (r > w) {
                w = r;
            }
        }
    }
    return w;
}

static void bo_age(auth_bo_t *b, uint64_t now)
{
    if (b->used && now >= b->last_ms && now - b->last_ms > AUTH_BO_FORGET_MS && now >= b->until_ms) {
        memset(b, 0, sizeof(*b));
    }
}

uint32_t auth_login_failed(auth_t *a, uint32_t ip, uint64_t now_ms)
{
    bo_age(&a->bo_global, now_ms);
    auth_bo_t *e = NULL, *oldest = &a->bo_ip[0];
    for (int i = 0; i < AUTH_BO_IPS; i++) {
        bo_age(&a->bo_ip[i], now_ms);
        if (a->bo_ip[i].used && a->bo_ip[i].ip == ip) {
            e = &a->bo_ip[i];
        }
        if (!a->bo_ip[i].used) {
            oldest = &a->bo_ip[i];   /* a free slot always wins */
        } else if (oldest->used && a->bo_ip[i].last_ms < oldest->last_ms) {
            oldest = &a->bo_ip[i];
        }
    }
    if (!e) {
        e = oldest;
        memset(e, 0, sizeof(*e));
        e->used = true;
        e->ip = ip;
    }
    e->fails++;
    e->last_ms = now_ms;
    e->until_ms = now_ms + auth_backoff_delay_ms(e->fails, AUTH_BO_IP_FREE, AUTH_BO_IP_BASE_MS, AUTH_BO_IP_CAP_MS);
    auth_bo_t *g = &a->bo_global;
    g->used = true;
    g->fails++;
    g->last_ms = now_ms;
    g->until_ms = now_ms + auth_backoff_delay_ms(g->fails, AUTH_BO_GLOBAL_FREE, AUTH_BO_GLOBAL_BASE_MS, AUTH_BO_GLOBAL_CAP_MS);
    return auth_login_wait_ms(a, ip, now_ms);
}

void auth_login_ok(auth_t *a, uint32_t ip)
{
    if (ip != 0 && !auth_ip_trusted(a, ip)) {
        a->trusted_ip[a->trusted_next % AUTH_TRUSTED_IPS] = ip;   /* oldest entry is replaced */
        a->trusted_next = (a->trusted_next + 1) % AUTH_TRUSTED_IPS;
    }
    for (int i = 0; i < AUTH_BO_IPS; i++) {
        if (a->bo_ip[i].used && a->bo_ip[i].ip == ip) {
            memset(&a->bo_ip[i], 0, sizeof(a->bo_ip[i]));
        }
    }
    memset(&a->bo_global, 0, sizeof(a->bo_global));
}

/* ------------------------------------------------------------------ headers + decision */

bool auth_cookie_get(const char *hdr, const char *name, char *out, size_t cap)
{
    if (!hdr || !name || !out || cap == 0) {
        return false;
    }
    size_t nl = strlen(name);
    const char *p = hdr;
    while (*p) {
        while (*p == ' ' || *p == ';') {
            p++;
        }
        const char *end = p;
        while (*end && *end != ';') {
            end++;
        }
        if ((size_t)(end - p) > nl && !strncmp(p, name, nl) && p[nl] == '=') {
            size_t vl = (size_t)(end - p) - nl - 1;
            if (vl >= cap) {
                return false;
            }
            memcpy(out, p + nl + 1, vl);
            out[vl] = 0;
            return true;
        }
        p = end;
    }
    return false;
}

bool auth_bearer_get(const char *hdr, const char **tok, size_t *len)
{
    if (!hdr) {
        return false;
    }
    static const char sch[] = "bearer ";
    for (size_t i = 0; i < sizeof(sch) - 1; i++) {
        char c = hdr[i];
        if (c == 0) {
            return false;
        }
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        if (c != sch[i]) {
            return false;
        }
    }
    const char *t = hdr + sizeof(sch) - 1;
    while (*t == ' ') {
        t++;
    }
    size_t n = strlen(t);
    while (n > 0 && (t[n - 1] == ' ' || t[n - 1] == '\t')) {
        n--;
    }
    *tok = t;
    *len = n;
    return true;
}

size_t auth_cookie_set_str(char *out, size_t cap, const char *session_id)
{
    int w = snprintf(out, cap, AUTH_COOKIE_NAME "=%s; HttpOnly; SameSite=Strict; Path=/; Max-Age=%u", session_id,
                     (unsigned)(AUTH_SESSION_MAX_MS / 1000));
    return (w < 0 || (size_t)w >= cap) ? 0 : (size_t)w;
}

size_t auth_cookie_clear_str(char *out, size_t cap)
{
    int w = snprintf(out, cap, AUTH_COOKIE_NAME "=; HttpOnly; SameSite=Strict; Path=/; Max-Age=0");
    return (w < 0 || (size_t)w >= cap) ? 0 : (size_t)w;
}

auth_decision_t auth_decide(auth_t *a, auth_policy_t policy, bool mutating, const char *cookie_hdr,
                            const char *authz_hdr, bool csrf_ok, uint64_t now_ms, uint32_t now_unix, auth_who_t *who)
{
    auth_who_t w = { AUTH_VIA_NONE, 0 };
    if (who) {
        *who = w;
    }
    if (policy == AUTH_POLICY_PUBLIC) {
        return AUTH_ALLOW;
    }
    if (policy == AUTH_POLICY_PUBLIC_CSRF) {
        return (mutating && !csrf_ok) ? AUTH_DENY_CSRF : AUTH_ALLOW;
    }
    if (a->kind == AUTH_CORRUPT) {
        return AUTH_DENY_CORRUPT;
    }
    if (policy == AUTH_POLICY_SETUP) {
        if (a->kind == AUTH_SET) {
            return AUTH_DENY_ALREADY_SET;
        }
        return csrf_ok ? AUTH_ALLOW : AUTH_DENY_CSRF;
    }
    /* PROTECTED / OPERATION / SESSION_ONLY */
    char sid[AUTH_SESSION_ID_LEN + 2];
    bool have_cookie = auth_cookie_get(cookie_hdr, AUTH_COOKIE_NAME, sid, sizeof(sid));
    const char *tok;
    size_t tl;
    if (auth_bearer_get(authz_hdr, &tok, &tl)) {
        if (policy == AUTH_POLICY_SESSION_ONLY) {
            return AUTH_DENY_SESSION_REQUIRED;
        }
        uint32_t id;
        if (!auth_token_check(a, tok, tl, now_unix, &id)) {
            return AUTH_DENY_UNAUTH;
        }
        if (have_cookie && mutating && !csrf_ok) {
            return AUTH_DENY_CSRF;   /* a browser that also sends our cookie keeps the Origin check */
        }
        if (who) {
            who->via = AUTH_VIA_TOKEN;
            who->token_id = id;
        }
        return AUTH_ALLOW;
    }
    if (have_cookie && auth_session_check(a, sid, strlen(sid), now_ms)) {
        if (mutating && !csrf_ok) {
            return AUTH_DENY_CSRF;
        }
        if (who) {
            who->via = AUTH_VIA_SESSION;
        }
        return AUTH_ALLOW;
    }
    if (a->kind == AUTH_UNSET) {
        return AUTH_DENY_SETUP_REQUIRED;    /* also with ops_open: nothing is open before the owner has set a password */
    }
    if (policy == AUTH_POLICY_OPERATION && a->ops_open) {
        return (mutating && !csrf_ok) ? AUTH_DENY_CSRF : AUTH_ALLOW;
    }
    return AUTH_DENY_UNAUTH;
}
