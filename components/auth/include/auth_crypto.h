/*
 * Crypto primitives used by the auth core. Two backends: auth_crypto_esp.c (mbedTLS + hardware RNG, firmware) and
 * test/auth_crypto_host.c (self-contained SHA-256/HMAC/PBKDF2 + /dev/urandom, host tests; checked against known vectors).
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUTH_HASH_LEN 32

/** Seed the random generator (firmware: mbedTLS CTR_DRBG seeded once from the hardware entropy source). Call once,
 *  before any auth_random(). 0 on success; on failure auth_random() keeps failing (fail closed). Host: no-op. */
int auth_crypto_init(void);

/** SHA-256 of in[0..n). */
void auth_sha256(const uint8_t *in, size_t n, uint8_t out[AUTH_HASH_LEN]);
/** PBKDF2-HMAC-SHA256 (RFC 8018). 0 on success. May yield the CPU periodically on the firmware (long iteration counts). */
int auth_pbkdf2_sha256(const uint8_t *pw, size_t pw_len, const uint8_t *salt, size_t salt_len, uint32_t iterations,
                       uint8_t *out, size_t out_len);
/** Cryptographically secure random bytes. 0 on success. */
int auth_random(uint8_t *buf, size_t n);

#ifdef __cplusplus
}
#endif
