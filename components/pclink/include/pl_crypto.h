/*
 * Portable crypto / encoding primitives for the PC agent link (no ESP-IDF headers; unit tested on the host).
 * The host tests (and the interop vectors produced by pc-agent's ldp-protocol crate) run the portable implementations in
 * pl_crypto.c. The firmware uses mbedTLS for HMAC-SHA256 / HKDF / X25519 (pl_crypto_mbedtls.c); that backend is checked by
 * pl_crypto_selftest() (known-answer test) at boot, not by the host vectors. Everything else here is shared.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PL_SHA256_LEN 32
#define PL_SHA1_LEN   20

typedef struct {
    uint32_t h[8];
    uint64_t total;
    uint8_t buf[64];
    size_t fill;
} pl_sha256_t;

void pl_sha256_init(pl_sha256_t *c);
void pl_sha256_update(pl_sha256_t *c, const void *data, size_t n);
void pl_sha256_final(pl_sha256_t *c, uint8_t out[PL_SHA256_LEN]);
void pl_sha256(const void *data, size_t n, uint8_t out[PL_SHA256_LEN]);

/** HMAC-SHA256 (RFC 2104). Any key length. false = the backend failed: out is zeroed and must NOT be used as a MAC (callers
 *  abort: never sign with it, never compare against it). */
bool pl_hmac_sha256(const uint8_t *key, size_t klen, const void *msg, size_t n, uint8_t out[PL_SHA256_LEN]);

/** HKDF-SHA256 (RFC 5869) for a single output block, 1 <= L <= 32, info <= 127 bytes. false = arguments out of range (out is
 *  left untouched: no key is produced, the caller must fail). */
bool pl_hkdf_sha256(const uint8_t *ikm, size_t ilen, const uint8_t *salt, size_t slen, const uint8_t *info, size_t infolen,
                    uint8_t *out, size_t l);

/** X25519 (RFC 7748). out = scalar * point. Returns false when the result is all zero (low-order point). */
bool pl_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
/* The portable implementations. They are what the host tests run and what pl_hmac_sha256 / pl_hkdf_sha256 / pl_x25519 call
 * on the host; the firmware build uses mbedTLS for those three (pl_crypto_mbedtls.c) and keeps these for the tests only. */
bool pl_soft_hmac_sha256(const uint8_t *key, size_t klen, const void *msg, size_t n, uint8_t out[PL_SHA256_LEN]);
bool pl_soft_hkdf_sha256(const uint8_t *ikm, size_t ilen, const uint8_t *salt, size_t slen, const uint8_t *info, size_t infolen,
                         uint8_t *out, size_t l);
bool pl_soft_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);

/** Known-answer test of the linked backend (RFC 7748 X25519, RFC 4231 HMAC, RFC 5869 HKDF). Run at boot; false = do not use the link. */
bool pl_crypto_selftest(void);

/** Public key for a secret: X25519(sk, 9). false = the backend failed (pk is all zero and must not be sent). */
bool pl_x25519_pub(uint8_t pk[32], const uint8_t sk[32]);

/** Constant-time equality of n bytes. */
bool pl_ct_eq(const void *a, const void *b, size_t n);

/** SHA-1 (only for the WebSocket handshake accept key, RFC 6455 4.2.2; never used for authentication). */
void pl_sha1(const void *data, size_t n, uint8_t out[PL_SHA1_LEN]);

/** Standard-alphabet base64 with padding. Writes a NUL-terminated string; returns its length, or 0 if cap is too small. */
size_t pl_b64_encode(const void *data, size_t n, char *out, size_t cap);
/** Strict decoder (standard alphabet, padding required, no whitespace, canonical trailing bits). Returns the byte count or -1. */
int pl_b64_decode(const char *s, size_t slen, uint8_t *out, size_t cap);
/** Decoded size of a valid base64 string of slen chars (slen % 4 == 0), upper bound. */
static inline size_t pl_b64_max_decoded(size_t slen) { return slen / 4 * 3; }

/** Lower-case hex of n bytes into out (2n+1 bytes, NUL-terminated). */
void pl_hex(const uint8_t *in, size_t n, char *out);
/** Parse exactly 2n hex digits (either case). */
bool pl_unhex(const char *s, size_t slen, uint8_t *out, size_t n);

/** Zero memory in a way the optimiser may not remove. */
void pl_wipe(void *p, size_t n);

uint32_t pl_crc32(const void *data, size_t n);

/** True when s[0..n) is well-formed UTF-8 (no overlongs, surrogates or > U+10FFFF). NUL bytes are accepted here. */
bool pl_utf8_valid(const char *s, size_t n);
/** Largest length <= max of the NUL-terminated s that ends on a UTF-8 character boundary (strlen(s) when it fits). */
size_t pl_utf8_trunc_len(const char *s, size_t max);
/** Remove an incomplete UTF-8 sequence at the end of s (what snprintf() leaves when it cuts in the middle of a character). */
void pl_utf8_trim(char *s);

#ifdef PL_CRYPTO_FAULT_INJECT
/* host tests only: make the portable backend report a failure (HMAC / X25519) to exercise the callers' abort paths */
extern bool pl_fault_hmac, pl_fault_x25519;
#endif

#ifdef __cplusplus
}
#endif
