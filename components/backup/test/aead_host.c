/* Host reference implementation of AES-256-GCM (backup.h backend) for the unit tests only: straightforward, NOT constant time,
 * NOT for the firmware (which uses PSA, backup_crypto_esp.c). Checked against NIST / OpenSSL known answers in test_backup.c. */
#include <string.h>
#include "backup.h"

static uint8_t SBOX[256];
static int sbox_ready;

static uint8_t xt(uint8_t x)
{
    return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0));
}

static void sbox_init(void)
{
    if (sbox_ready) {
        return;
    }
    /* generate the AES S-box: multiplicative inverse in GF(2^8) + affine transform */
    uint8_t p = 1, q = 1;
    do {
        p = p ^ (uint8_t)(p << 1) ^ ((p & 0x80) ? 0x1b : 0);       /* p *= 3 */
        q ^= (uint8_t)(q << 1);                                    /* q /= 3 */
        q ^= (uint8_t)(q << 2);
        q ^= (uint8_t)(q << 4);
        if (q & 0x80) {
            q ^= 0x09;
        }
        uint8_t x = q ^ (uint8_t)((q << 1) | (q >> 7)) ^ (uint8_t)((q << 2) | (q >> 6)) ^ (uint8_t)((q << 3) | (q >> 5)) ^
                    (uint8_t)((q << 4) | (q >> 4));
        SBOX[p] = x ^ 0x63;
    } while (p != 1);
    SBOX[0] = 0x63;
    sbox_ready = 1;
}

typedef struct { uint8_t rk[15][16]; } aes_t;

static void aes_key(aes_t *a, const uint8_t key[32])
{
    sbox_init();
    uint8_t w[240];
    memcpy(w, key, 32);
    uint8_t rcon = 1;
    for (int i = 32; i < 240; i += 4) {
        uint8_t t[4];
        memcpy(t, w + i - 4, 4);
        if (i % 32 == 0) {
            uint8_t t0 = t[0];
            t[0] = SBOX[t[1]] ^ rcon;
            t[1] = SBOX[t[2]];
            t[2] = SBOX[t[3]];
            t[3] = SBOX[t0];
            rcon = xt(rcon);
        } else if (i % 32 == 16) {
            for (int j = 0; j < 4; j++) {
                t[j] = SBOX[t[j]];
            }
        }
        for (int j = 0; j < 4; j++) {
            w[i + j] = w[i + j - 32] ^ t[j];
        }
    }
    memcpy(a->rk, w, 240);
}

static void aes_enc(const aes_t *a, const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    for (int i = 0; i < 16; i++) {
        s[i] = in[i] ^ a->rk[0][i];
    }
    for (int r = 1; r <= 14; r++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) {   /* SubBytes + ShiftRows */
            t[i] = SBOX[s[(i + 4 * (i % 4)) % 16]];
        }
        if (r < 14) {                    /* MixColumns */
            for (int c = 0; c < 4; c++) {
                uint8_t *col = t + 4 * c, c0 = col[0], c1 = col[1], c2 = col[2], c3 = col[3];
                col[0] = xt(c0) ^ (xt(c1) ^ c1) ^ c2 ^ c3;
                col[1] = c0 ^ xt(c1) ^ (xt(c2) ^ c2) ^ c3;
                col[2] = c0 ^ c1 ^ xt(c2) ^ (xt(c3) ^ c3);
                col[3] = (xt(c0) ^ c0) ^ c1 ^ c2 ^ xt(c3);
            }
        }
        for (int i = 0; i < 16; i++) {
            s[i] = t[i] ^ a->rk[r][i];
        }
    }
    memcpy(out, s, 16);
}

/* GF(2^128) multiply (bitwise, GCM bit order) */
static void gmul(uint8_t x[16], const uint8_t h[16])
{
    uint8_t z[16] = { 0 }, v[16];
    memcpy(v, h, 16);
    for (int i = 0; i < 128; i++) {
        if (x[i / 8] & (0x80 >> (i % 8))) {
            for (int j = 0; j < 16; j++) {
                z[j] ^= v[j];
            }
        }
        int lsb = v[15] & 1;
        for (int j = 15; j > 0; j--) {
            v[j] = (uint8_t)((v[j] >> 1) | (v[j - 1] << 7));
        }
        v[0] >>= 1;
        if (lsb) {
            v[0] ^= 0xe1;
        }
    }
    memcpy(x, z, 16);
}

static void ghash(uint8_t y[16], const uint8_t h[16], const uint8_t *d, size_t n)
{
    for (size_t i = 0; i < n; i += 16) {
        size_t k = n - i < 16 ? n - i : 16;
        for (size_t j = 0; j < k; j++) {
            y[j] ^= d[i + j];
        }
        gmul(y, h);
    }
}

static void inc32(uint8_t c[16])
{
    for (int i = 15; i >= 12; i--) {
        if (++c[i]) {
            break;
        }
    }
}

static void gcm(const uint8_t key[32], const uint8_t iv[12], const uint8_t *aad, size_t al, const uint8_t *in, size_t n, uint8_t *out,
                uint8_t tag[16], int encrypt)
{
    aes_t a;
    aes_key(&a, key);
    uint8_t h[16] = { 0 }, j0[16], ctr[16], ks[16], y[16] = { 0 };
    aes_enc(&a, h, h);
    memcpy(j0, iv, 12);
    j0[12] = j0[13] = j0[14] = 0;
    j0[15] = 1;
    memcpy(ctr, j0, 16);
    ghash(y, h, aad, al);
    if (!encrypt) {
        ghash(y, h, in, n);
    }
    for (size_t i = 0; i < n; i += 16) {
        inc32(ctr);
        aes_enc(&a, ctr, ks);
        size_t k = n - i < 16 ? n - i : 16;
        for (size_t j = 0; j < k; j++) {
            out[i + j] = in[i + j] ^ ks[j];
        }
    }
    if (encrypt) {
        ghash(y, h, out, n);
    }
    uint8_t lens[16] = { 0 };
    uint64_t ab = (uint64_t)al * 8, cb = (uint64_t)n * 8;
    for (int i = 0; i < 8; i++) {
        lens[7 - i] = (uint8_t)(ab >> (8 * i));
        lens[15 - i] = (uint8_t)(cb >> (8 * i));
    }
    ghash(y, h, lens, 16);
    aes_enc(&a, j0, ks);
    for (int i = 0; i < 16; i++) {
        tag[i] = y[i] ^ ks[i];
    }
}

int bk_aes256gcm_seal(const uint8_t key[BK_KEY_LEN], const uint8_t iv[BK_IV_LEN], const uint8_t *aad, size_t aad_len,
                      const uint8_t *pt, size_t n, uint8_t *ct, uint8_t tag[BK_TAG_LEN])
{
    gcm(key, iv, aad, aad_len, pt, n, ct, tag, 1);
    return 0;
}

int bk_aes256gcm_open(const uint8_t key[BK_KEY_LEN], const uint8_t iv[BK_IV_LEN], const uint8_t *aad, size_t aad_len,
                      const uint8_t *ct, size_t n, const uint8_t tag[BK_TAG_LEN], uint8_t *pt)
{
    uint8_t t[16], diff = 0;
    gcm(key, iv, aad, aad_len, ct, n, pt, t, 0);
    for (int i = 0; i < 16; i++) {
        diff |= (uint8_t)(t[i] ^ tag[i]);
    }
    if (diff) {
        memset(pt, 0, n);
        return BK_E_AUTH;
    }
    return 0;
}
