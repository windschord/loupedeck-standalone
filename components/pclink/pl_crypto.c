#include <string.h>
#include "pl_crypto.h"

/* ------------------------------------------------------------------ SHA-256 (FIPS 180-4) */

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(uint32_t h[8], const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR32(w[i - 15], 7) ^ ROR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR32(w[i - 2], 17) ^ ROR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + S1 + ch + K256[i] + w[i];
        uint32_t S0 = ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

void pl_sha256_init(pl_sha256_t *c)
{
    static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(c->h, iv, sizeof(iv));
    c->total = 0;
    c->fill = 0;
}

void pl_sha256_update(pl_sha256_t *c, const void *data, size_t n)
{
    const uint8_t *p = data;
    c->total += n;
    if (c->fill) {
        size_t take = 64 - c->fill < n ? 64 - c->fill : n;
        memcpy(c->buf + c->fill, p, take);
        c->fill += take;
        p += take;
        n -= take;
        if (c->fill < 64) {
            return;
        }
        sha256_block(c->h, c->buf);
        c->fill = 0;
    }
    while (n >= 64) {
        sha256_block(c->h, p);
        p += 64;
        n -= 64;
    }
    if (n) {
        memcpy(c->buf, p, n);
        c->fill = n;
    }
}

void pl_sha256_final(pl_sha256_t *c, uint8_t out[PL_SHA256_LEN])
{
    uint64_t bits = c->total * 8;
    uint8_t pad[72] = { 0x80 };
    size_t padlen = (c->fill < 56) ? 56 - c->fill : 120 - c->fill;
    for (int i = 0; i < 8; i++) {
        pad[padlen + (size_t)i] = (uint8_t)(bits >> (56 - 8 * i));
    }
    pl_sha256_update(c, pad, padlen + 8);
    for (int i = 0; i < 8; i++) {
        out[i * 4] = (uint8_t)(c->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(c->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(c->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)c->h[i];
    }
    pl_wipe(c, sizeof(*c));
}

void pl_sha256(const void *data, size_t n, uint8_t out[PL_SHA256_LEN])
{
    pl_sha256_t c;
    pl_sha256_init(&c);
    pl_sha256_update(&c, data, n);
    pl_sha256_final(&c, out);
}

bool pl_soft_hmac_sha256(const uint8_t *key, size_t klen, const void *msg, size_t n, uint8_t out[PL_SHA256_LEN])
{
    uint8_t k[64] = { 0 };
    if (klen > 64) {
        pl_sha256(key, klen, k);
    } else if (klen) {
        memcpy(k, key, klen);
    }
    uint8_t ipad[64], opad[64], inner[PL_SHA256_LEN];
    for (int i = 0; i < 64; i++) {
        ipad[i] = k[i] ^ 0x36;
        opad[i] = k[i] ^ 0x5c;
    }
    pl_sha256_t c;
    pl_sha256_init(&c);
    pl_sha256_update(&c, ipad, 64);
    pl_sha256_update(&c, msg, n);
    pl_sha256_final(&c, inner);
    pl_sha256_init(&c);
    pl_sha256_update(&c, opad, 64);
    pl_sha256_update(&c, inner, sizeof(inner));
    pl_sha256_final(&c, out);
    pl_wipe(k, sizeof(k));
    pl_wipe(ipad, sizeof(ipad));
    pl_wipe(opad, sizeof(opad));
    pl_wipe(inner, sizeof(inner));
    return true;                    /* the portable code cannot fail; the bool keeps the contract of the mbedTLS backend */
}

bool pl_ct_eq(const void *a, const void *b, size_t n)
{
    const volatile uint8_t *x = a, *y = b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) {
        d |= (uint8_t)(x[i] ^ y[i]);
    }
    return d == 0;
}

void pl_wipe(void *p, size_t n)
{
    volatile uint8_t *v = p;
    while (n--) {
        *v++ = 0;
    }
}

/* ------------------------------------------------------------------ SHA-1 (FIPS 180-4) */

#define ROL32(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

static void sha1_block(uint32_t h[5], const uint8_t *p)
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    }
    for (int i = 16; i < 80; i++) {
        w[i] = ROL32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5a827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ed9eba1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc; }
        else { f = b ^ c ^ d; k = 0xca62c1d6; }
        uint32_t t = ROL32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = ROL32(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

void pl_sha1(const void *data, size_t n, uint8_t out[PL_SHA1_LEN])
{
    uint32_t h[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
    const uint8_t *p = data;
    uint64_t bits = (uint64_t)n * 8;
    size_t left = n;
    while (left >= 64) {
        sha1_block(h, p);
        p += 64;
        left -= 64;
    }
    uint8_t tail[128] = { 0 };
    memcpy(tail, p, left);
    tail[left] = 0x80;
    size_t tl = left < 56 ? 64 : 128;
    for (int i = 0; i < 8; i++) {
        tail[tl - 8 + (size_t)i] = (uint8_t)(bits >> (56 - 8 * i));
    }
    sha1_block(h, tail);
    if (tl == 128) {
        sha1_block(h, tail + 64);
    }
    for (int i = 0; i < 5; i++) {
        out[i * 4] = (uint8_t)(h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)h[i];
    }
}

/* ------------------------------------------------------------------ base64 / hex */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t pl_b64_encode(const void *data, size_t n, char *out, size_t cap)
{
    const uint8_t *p = data;
    size_t need = (n + 2) / 3 * 4;
    if (cap < need + 1) {
        return 0;
    }
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16;
        if (i + 1 < n) { v |= (uint32_t)p[i + 1] << 8; }
        if (i + 2 < n) { v |= p[i + 2]; }
        out[o++] = B64[(v >> 18) & 63];
        out[o++] = B64[(v >> 12) & 63];
        out[o++] = i + 1 < n ? B64[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < n ? B64[v & 63] : '=';
    }
    out[o] = 0;
    return o;
}

static int b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') { return c - 'A'; }
    if (c >= 'a' && c <= 'z') { return c - 'a' + 26; }
    if (c >= '0' && c <= '9') { return c - '0' + 52; }
    if (c == '+') { return 62; }
    if (c == '/') { return 63; }
    return -1;
}

int pl_b64_decode(const char *s, size_t slen, uint8_t *out, size_t cap)
{
    if (slen % 4 != 0) {
        return -1;
    }
    size_t o = 0;
    for (size_t i = 0; i < slen; i += 4) {
        int v[4];
        int pad = 0;
        for (int j = 0; j < 4; j++) {
            char c = s[i + (size_t)j];
            if (c == '=') {
                /* padding only in the last quantum, last 1 or 2 positions */
                if (i + 4 != slen || j < 2) {
                    return -1;
                }
                pad++;
                v[j] = 0;
            } else {
                if (pad) {
                    return -1;
                }
                v[j] = b64_val(c);
                if (v[j] < 0) {
                    return -1;
                }
            }
        }
        size_t take = 3 - (size_t)pad;
        if (o + take > cap) {
            return -1;
        }
        uint32_t x = (uint32_t)v[0] << 18 | (uint32_t)v[1] << 12 | (uint32_t)v[2] << 6 | (uint32_t)v[3];
        /* canonical: unused trailing bits must be zero */
        if ((pad == 2 && (x & 0xffff)) || (pad == 1 && (x & 0xff))) {
            return -1;
        }
        out[o++] = (uint8_t)(x >> 16);
        if (take > 1) { out[o++] = (uint8_t)(x >> 8); }
        if (take > 2) { out[o++] = (uint8_t)x; }
    }
    return (int)o;
}

void pl_hex(const uint8_t *in, size_t n, char *out)
{
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2] = d[in[i] >> 4];
        out[i * 2 + 1] = d[in[i] & 15];
    }
    out[n * 2] = 0;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
}

bool pl_unhex(const char *s, size_t slen, uint8_t *out, size_t n)
{
    if (slen != n * 2) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        int hi = hexval(s[i * 2]), lo = hexval(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = (uint8_t)(hi << 4 | lo);
    }
    return true;
}

uint32_t pl_crc32(const void *data, size_t n)
{
    const uint8_t *p = data;
    uint32_t crc = 0xffffffffu;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xedb88320u & (uint32_t)-(int32_t)(crc & 1));
        }
    }
    return ~crc;
}

bool pl_utf8_valid(const char *s, size_t n)
{
    const uint8_t *p = (const uint8_t *)s;
    size_t i = 0;
    while (i < n) {
        uint8_t c = p[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        size_t len;
        uint32_t cp;
        if (c >= 0xc2 && c <= 0xdf) { len = 2; cp = c & 0x1f; }
        else if (c >= 0xe0 && c <= 0xef) { len = 3; cp = c & 0x0f; }
        else if (c >= 0xf0 && c <= 0xf4) { len = 4; cp = c & 0x07; }
        else { return false; }
        if (i + len > n) {
            return false;
        }
        for (size_t j = 1; j < len; j++) {
            if ((p[i + j] & 0xc0) != 0x80) {
                return false;
            }
            cp = cp << 6 | (p[i + j] & 0x3f);
        }
        if ((len == 3 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) || (len == 4 && (cp < 0x10000 || cp > 0x10ffff))) {
            return false;
        }
        i += len;
    }
    return true;
}

size_t pl_utf8_trunc_len(const char *s, size_t max)
{
    size_t n = strlen(s);
    if (n <= max) {
        return n;
    }
    while (max > 0 && ((unsigned char)s[max] & 0xc0) == 0x80) {
        max--;          /* s[max] would be a continuation byte: the character starts earlier */
    }
    return max;
}

void pl_utf8_trim(char *s)
{
    size_t n = strlen(s), i = n, back = 0;
    while (i > 0 && back < 4 && ((unsigned char)s[i - 1] & 0xc0) == 0x80) {
        i--;
        back++;
    }
    if (i == 0) {
        return;
    }
    unsigned char c = (unsigned char)s[i - 1];
    size_t need = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1;
    if (need > 1 && back + 1 < need) {
        s[i - 1] = 0;   /* an incomplete trailing sequence */
    }
}

/* ------------------------------------------------------------------ HKDF */

bool pl_soft_hkdf_sha256(const uint8_t *ikm, size_t ilen, const uint8_t *salt, size_t slen, const uint8_t *info, size_t infolen,
                         uint8_t *out, size_t l)
{
    uint8_t prk[PL_SHA256_LEN], t[PL_SHA256_LEN], buf[128];
    if (!out || l == 0 || l > PL_SHA256_LEN || infolen > sizeof(buf) - 1) {
        return false;                       /* out of range: the caller must see the failure (no usable key is produced) */
    }
    memcpy(buf, info, infolen);
    buf[infolen] = 1;
    if (!pl_soft_hmac_sha256(salt, slen, ikm, ilen, prk) || !pl_soft_hmac_sha256(prk, sizeof(prk), buf, infolen + 1, t)) {
        pl_wipe(prk, sizeof(prk));
        pl_wipe(t, sizeof(t));
        return false;
    }
    memcpy(out, t, l);
    pl_wipe(prk, sizeof(prk));
    pl_wipe(t, sizeof(t));
    return true;
}

/* ------------------------------------------------------------------ X25519 (TweetNaCl field arithmetic) */

typedef int64_t gf[16];

static void car25519(gf o)
{
    for (int i = 0; i < 16; i++) {
        o[i] += (1LL << 16);
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * (1LL << 16);
    }
}

static void sel25519(gf p, gf q, int64_t b)
{
    int64_t c = ~(b - 1);
    for (int i = 0; i < 16; i++) {
        int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void pack25519(uint8_t *o, const gf n)
{
    gf m, t;
    for (int i = 0; i < 16; i++) {
        t[i] = n[i];
    }
    car25519(t);
    car25519(t);
    car25519(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int64_t b = (m[15] >> 16) & 1;
        m[14] &= 0xffff;
        sel25519(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) {
        o[2 * i] = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

static void unpack25519(gf o, const uint8_t *n)
{
    for (int i = 0; i < 16; i++) {
        o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    }
    o[15] &= 0x7fff;
}

static void fadd(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; i++) {
        o[i] = a[i] + b[i];
    }
}

static void fsub(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; i++) {
        o[i] = a[i] - b[i];
    }
}

static void fmul(gf o, const gf a, const gf b)
{
    int64_t t[31] = { 0 };
    for (int i = 0; i < 16; i++) {
        for (int j = 0; j < 16; j++) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; i++) {
        t[i] += 38 * t[i + 16];
    }
    for (int i = 0; i < 16; i++) {
        o[i] = t[i];
    }
    car25519(o);
    car25519(o);
}

static void finv(gf o, const gf i)
{
    gf c;
    for (int a = 0; a < 16; a++) {
        c[a] = i[a];
    }
    for (int a = 253; a >= 0; a--) {
        fmul(c, c, c);
        if (a != 2 && a != 4) {
            fmul(c, c, i);
        }
    }
    for (int a = 0; a < 16; a++) {
        o[a] = c[a];
    }
}

bool pl_soft_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    static const gf k121665 = { 0xDB41, 1 };
    uint8_t z[32];
    gf x, a = { 1 }, b, c = { 0 }, d = { 1 }, e, f;
    memcpy(z, scalar, 32);
    z[31] = (uint8_t)((z[31] & 127) | 64);
    z[0] &= 248;
    unpack25519(x, point);
    for (int i = 0; i < 16; i++) {
        b[i] = x[i];
    }
    for (int i = 254; i >= 0; --i) {
        int64_t r = (z[i >> 3] >> (i & 7)) & 1;
        sel25519(a, b, r);
        sel25519(c, d, r);
        fadd(e, a, c);
        fsub(a, a, c);
        fadd(c, b, d);
        fsub(b, b, d);
        fmul(d, e, e);
        fmul(f, a, a);
        fmul(a, c, a);
        fmul(c, b, e);
        fadd(e, a, c);
        fsub(a, a, c);
        fmul(b, a, a);
        fsub(c, d, f);
        fmul(a, c, k121665);
        fadd(a, a, d);
        fmul(c, c, a);
        fmul(a, d, f);
        fmul(d, b, x);
        fmul(b, e, e);
        sel25519(a, b, r);
        sel25519(c, d, r);
    }
    finv(c, c);
    fmul(a, a, c);
    pack25519(out, a);
    pl_wipe(z, sizeof(z));
    pl_wipe(a, sizeof(a));          /* the work area holds the shared secret and values derived from the scalar */
    pl_wipe(b, sizeof(b));
    pl_wipe(c, sizeof(c));
    pl_wipe(d, sizeof(d));
    pl_wipe(e, sizeof(e));
    pl_wipe(f, sizeof(f));
    pl_wipe(x, sizeof(x));
    uint8_t acc = 0;
    for (int i = 0; i < 32; i++) {
        acc |= out[i];
    }
    return acc != 0;
}

/* ------------------------------------------------------------------ public API: the backend

 * Firmware: mbedTLS (pl_crypto_mbedtls.c, PL_CRYPTO_MBEDTLS defined by the component's CMakeLists). Host tests: this
 * portable code. The known-answer self-test below runs against whichever backend is linked; the firmware runs it at boot
 * and keeps the link off when it fails. */
#ifndef PL_CRYPTO_MBEDTLS
#ifdef PL_CRYPTO_FAULT_INJECT
bool pl_fault_hmac, pl_fault_x25519;
#endif
bool pl_hmac_sha256(const uint8_t *key, size_t klen, const void *msg, size_t n, uint8_t out[PL_SHA256_LEN])
{
#ifdef PL_CRYPTO_FAULT_INJECT
    if (pl_fault_hmac) {
        memset(out, 0, PL_SHA256_LEN);
        return false;
    }
#endif
    return pl_soft_hmac_sha256(key, klen, msg, n, out);
}

bool pl_hkdf_sha256(const uint8_t *ikm, size_t ilen, const uint8_t *salt, size_t slen, const uint8_t *info, size_t infolen,
                    uint8_t *out, size_t l)
{
    return pl_soft_hkdf_sha256(ikm, ilen, salt, slen, info, infolen, out, l);
}

bool pl_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
#ifdef PL_CRYPTO_FAULT_INJECT
    if (pl_fault_x25519) {
        memset(out, 0, 32);
        return false;
    }
#endif
    return pl_soft_x25519(out, scalar, point);
}
#endif

bool pl_x25519_pub(uint8_t pk[32], const uint8_t sk[32])
{
    uint8_t base[32] = { 9 };
    return pl_x25519(pk, sk, base);
}

/* ------------------------------------------------------------------ boot-time known-answer self-test */

bool pl_crypto_selftest(void)
{
    bool ok = true;
    uint8_t o[32], s[32], u[32], exp[32];
    /* RFC 7748 5.2, first vector */
    ok = ok && pl_unhex("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4", 64, s, 32) &&
         pl_unhex("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c", 64, u, 32) &&
         pl_unhex("c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552", 64, exp, 32);
    ok = ok && pl_x25519(o, s, u) && pl_ct_eq(o, exp, 32);
    /* a low-order point must give "false" (all-zero output) */
    uint8_t zero[32] = { 0 };
    ok = ok && !pl_x25519(o, s, zero);
    /* RFC 4231 test case 1 */
    uint8_t key[20], mac[32];
    memset(key, 0x0b, sizeof(key));
    ok = ok && pl_hmac_sha256(key, sizeof(key), "Hi There", 8, mac);
    ok = ok && pl_unhex("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", 64, exp, 32) && pl_ct_eq(mac, exp, 32);
    /* RFC 5869 test case 1 (first 32 bytes of the OKM) */
    uint8_t ikm[22], salt[13], info[10];
    memset(ikm, 0x0b, sizeof(ikm));
    for (int i = 0; i < 13; i++) {
        salt[i] = (uint8_t)i;
    }
    for (int i = 0; i < 10; i++) {
        info[i] = (uint8_t)(0xf0 + i);
    }
    ok = ok && pl_hkdf_sha256(ikm, sizeof(ikm), salt, sizeof(salt), info, sizeof(info), o, 32) &&
         pl_unhex("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf", 64, exp, 32) && pl_ct_eq(o, exp, 32);
    /* out-of-range arguments are refused */
    ok = ok && !pl_hkdf_sha256(ikm, sizeof(ikm), salt, sizeof(salt), info, sizeof(info), o, 33);
    pl_wipe(o, sizeof(o));
    pl_wipe(s, sizeof(s));
    return ok;
}
