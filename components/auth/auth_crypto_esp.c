/* Firmware backend of auth_crypto.h: PSA Crypto (SHA-256, HMAC-SHA256; mbedTLS 4 / ESP-IDF 6), and an HMAC_DRBG
 * (NIST SP 800-90A, SHA-256) seeded once from the hardware entropy source.
 *
 * ESP-IDF 6 ships mbedTLS 4 (TF-PSA-Crypto): the legacy mbedtls_md_hmac_* and mbedtls_ctr_drbg_* APIs are gone, so HMAC
 * goes through psa_mac_* and the DRBG is implemented here on top of it (same semantics as before: seeded once from
 * esp_fill_random() inside the bootloader_random window, never reseeded, fail closed). The boot self-test
 * (auth_crypto_selftest) and the host known-answer tests check the PBKDF2 / SHA-256 outputs. */
#include "auth_crypto.h"
#include <stdbool.h>
#include <string.h>
#include "bootloader_random.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "psa/crypto.h"

#define HMAC_ALG PSA_ALG_HMAC(PSA_ALG_SHA_256)

static void wipe(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) {
        *v++ = 0;
    }
}

/* Import an HMAC-SHA256 key. HMAC pads the key with zeros to the block size, so an empty key is the same as one zero byte
 * (PSA refuses a zero-length key). */
static int hmac_key(const uint8_t *k, size_t klen, psa_key_id_t *id)
{
    static const uint8_t zero = 0;
    psa_key_attributes_t at = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&at, PSA_KEY_TYPE_HMAC);
    psa_set_key_usage_flags(&at, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&at, HMAC_ALG);
    if (klen == 0) {
        k = &zero;
        klen = 1;
    }
    int rc = psa_import_key(&at, k, klen, id) == PSA_SUCCESS ? 0 : -1;
    psa_reset_key_attributes(&at);
    return rc;
}

/* HMAC-SHA256(key, a || b || c) with a key of up to 32 bytes. */
static int hmac3(const uint8_t key[AUTH_HASH_LEN], const uint8_t *a, size_t an, const uint8_t *b, size_t bn,
                 const uint8_t *c, size_t cn, uint8_t out[AUTH_HASH_LEN])
{
    psa_key_id_t id;
    if (hmac_key(key, AUTH_HASH_LEN, &id) != 0) {
        return -1;
    }
    psa_mac_operation_t op = PSA_MAC_OPERATION_INIT;
    size_t ol = 0;
    int rc = -1;
    if (psa_mac_sign_setup(&op, id, HMAC_ALG) == PSA_SUCCESS &&
        (an == 0 || psa_mac_update(&op, a, an) == PSA_SUCCESS) &&
        (bn == 0 || psa_mac_update(&op, b, bn) == PSA_SUCCESS) &&
        (cn == 0 || psa_mac_update(&op, c, cn) == PSA_SUCCESS) &&
        psa_mac_sign_finish(&op, out, AUTH_HASH_LEN, &ol) == PSA_SUCCESS && ol == AUTH_HASH_LEN) {
        rc = 0;
    } else {
        psa_mac_abort(&op);
    }
    psa_destroy_key(id);
    return rc;
}

/* PBKDF2 of 100k iterations keeps the CPU busy for seconds: give the idle task (task watchdog) and other tasks a tick regularly. */
#define YIELD_EVERY 2048u

void auth_sha256(const uint8_t *in, size_t n, uint8_t out[AUTH_HASH_LEN])
{
    size_t ol = 0;
    if (psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_compute(PSA_ALG_SHA_256, in, n, out, AUTH_HASH_LEN, &ol) != PSA_SUCCESS || ol != AUTH_HASH_LEN) {
        memset(out, 0, AUTH_HASH_LEN);   /* cannot happen with a working PSA; callers compare / derive, never trust a zero hash */
    }
}

int auth_pbkdf2_sha256(const uint8_t *pw, size_t pw_len, const uint8_t *salt, size_t salt_len, uint32_t iterations,
                       uint8_t *out, size_t out_len)
{
    if (iterations == 0 || psa_crypto_init() != PSA_SUCCESS) {
        return -1;
    }
    psa_key_id_t id;
    uint8_t u[AUTH_HASH_LEN], t[AUTH_HASH_LEN];   /* secret intermediate values: wiped on every exit */
    memset(u, 0, sizeof(u));
    memset(t, 0, sizeof(t));
    if (hmac_key(pw, pw_len, &id) != 0) {
        return -1;
    }
    int rc = -1;
    for (uint32_t blk = 1; out_len > 0; blk++) {
        uint8_t be[4] = { (uint8_t)(blk >> 24), (uint8_t)(blk >> 16), (uint8_t)(blk >> 8), (uint8_t)blk };
        psa_mac_operation_t op = PSA_MAC_OPERATION_INIT;
        size_t ol = 0;
        if (psa_mac_sign_setup(&op, id, HMAC_ALG) != PSA_SUCCESS ||
            (salt_len && psa_mac_update(&op, salt, salt_len) != PSA_SUCCESS) ||
            psa_mac_update(&op, be, 4) != PSA_SUCCESS ||
            psa_mac_sign_finish(&op, u, sizeof(u), &ol) != PSA_SUCCESS || ol != sizeof(u)) {
            psa_mac_abort(&op);
            goto done;
        }
        memcpy(t, u, sizeof(t));
        for (uint32_t i = 1; i < iterations; i++) {
            uint8_t v[AUTH_HASH_LEN];
            if (psa_mac_compute(id, HMAC_ALG, u, sizeof(u), v, sizeof(v), &ol) != PSA_SUCCESS || ol != sizeof(v)) {
                wipe(v, sizeof(v));
                goto done;
            }
            memcpy(u, v, sizeof(u));
            wipe(v, sizeof(v));
            for (int j = 0; j < AUTH_HASH_LEN; j++) {
                t[j] ^= u[j];
            }
            if (i % YIELD_EVERY == 0) {
                vTaskDelay(1);
            }
        }
        size_t k = out_len < sizeof(t) ? out_len : sizeof(t);
        memcpy(out, t, k);
        out += k;
        out_len -= k;
    }
    rc = 0;
done:
    psa_destroy_key(id);
    wipe(u, sizeof(u));
    wipe(t, sizeof(t));
    return rc;
}

/* ---- random numbers ----
 * esp_fill_random() is only documented as true random while the SAR-ADC entropy source is enabled, which on a chip
 * without radio (ESP32-P4) is not the case once the app runs. So: enable that source ONLY for the one-time seeding
 * (bootloader_random_enable/disable), and draw everything from an HMAC_DRBG (SP 800-90A, SHA-256) afterwards. mbedTLS 4 has
 * no application-seeded DRBG any more (its PSA RNG calls esp_fill_random() on every request), hence this small DRBG.
 * It is never reseeded, and generation fails closed when it is not seeded. bootloader_random_enable() cannot be combined
 * with ADC use: call auth_crypto_init() before anything starts the ADC (docs/AUTH.md, known limitations). */
#define SEED_LEN 48u                      /* 32 bytes entropy + 16 bytes nonce, both from the TRNG */
#define DRBG_MAX_REQUESTS (1u << 30)      /* far below the 2^48 of SP 800-90A; fail closed beyond */
static uint8_t s_k[AUTH_HASH_LEN], s_v[AUTH_HASH_LEN];
static uint32_t s_requests;
static SemaphoreHandle_t s_drbg_lock;
static bool s_drbg_ok;

/* HMAC_DRBG_Update(data) */
static int drbg_update(const uint8_t *data, size_t n)
{
    static const uint8_t b0 = 0x00, b1 = 0x01;
    uint8_t nk[AUTH_HASH_LEN];
    if (hmac3(s_k, s_v, sizeof(s_v), &b0, 1, data, n, nk) != 0) {
        return -1;
    }
    memcpy(s_k, nk, sizeof(s_k));
    if (hmac3(s_k, s_v, sizeof(s_v), NULL, 0, NULL, 0, nk) != 0) {
        wipe(nk, sizeof(nk));
        return -1;
    }
    memcpy(s_v, nk, sizeof(s_v));
    int rc = 0;
    if (n > 0) {
        if (hmac3(s_k, s_v, sizeof(s_v), &b1, 1, data, n, nk) != 0) {
            rc = -1;
        } else {
            memcpy(s_k, nk, sizeof(s_k));
            rc = hmac3(s_k, s_v, sizeof(s_v), NULL, 0, NULL, 0, nk);
            if (rc == 0) {
                memcpy(s_v, nk, sizeof(s_v));
            }
        }
    }
    wipe(nk, sizeof(nk));
    return rc;
}

int auth_crypto_init(void)
{
    if (s_drbg_ok) {
        return 0;
    }
    if (!s_drbg_lock) {
        s_drbg_lock = xSemaphoreCreateMutex();
        if (!s_drbg_lock) {
            return -1;
        }
    }
    xSemaphoreTake(s_drbg_lock, portMAX_DELAY);
    uint8_t seed[SEED_LEN + 7];
    bootloader_random_enable();
    esp_fill_random(seed, SEED_LEN);
    bootloader_random_disable();
    memcpy(seed + SEED_LEN, "ld-auth", 7);   /* personalization string */
    memset(s_k, 0x00, sizeof(s_k));
    memset(s_v, 0x01, sizeof(s_v));
    s_requests = 0;
    s_drbg_ok = psa_crypto_init() == PSA_SUCCESS && drbg_update(seed, sizeof(seed)) == 0;
    wipe(seed, sizeof(seed));
    if (!s_drbg_ok) {
        wipe(s_k, sizeof(s_k));
        wipe(s_v, sizeof(s_v));
    }
    xSemaphoreGive(s_drbg_lock);
    return s_drbg_ok ? 0 : -1;
}

int auth_random(uint8_t *buf, size_t n)
{
    if (!s_drbg_lock || !s_drbg_ok) {
        return -1;   /* not seeded: fail closed */
    }
    int rc = 0;
    xSemaphoreTake(s_drbg_lock, portMAX_DELAY);
    if (!s_drbg_ok || s_requests >= DRBG_MAX_REQUESTS) {
        rc = -1;
    }
    /* Hash_DRBG-style generate loop of HMAC_DRBG: V = HMAC(K, V), output V, then Update(none) */
    while (n > 0 && rc == 0) {
        uint8_t nv[AUTH_HASH_LEN];
        if (hmac3(s_k, s_v, sizeof(s_v), NULL, 0, NULL, 0, nv) != 0) {
            rc = -1;
            break;
        }
        memcpy(s_v, nv, sizeof(s_v));
        size_t k = n < sizeof(nv) ? n : sizeof(nv);
        memcpy(buf, nv, k);
        wipe(nv, sizeof(nv));
        buf += k;
        n -= k;
    }
    if (rc == 0) {
        rc = drbg_update(NULL, 0);
        s_requests++;
    }
    xSemaphoreGive(s_drbg_lock);
    return rc == 0 ? 0 : -1;
}
