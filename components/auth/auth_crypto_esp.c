/* Firmware backend of auth_crypto.h: mbedTLS (SHA-256, HMAC), and a CTR_DRBG seeded from the hardware entropy source.
 *
 * TODO(mbedTLS 4 / ESP-IDF 6, PR #40): this file uses the mbedtls_md_* (hmac_starts/reset/update/finish) and the
 * mbedtls_ctr_drbg_* APIs of mbedTLS 3.x. mbedTLS 4 (TF-PSA-Crypto) removes or changes them (PSA is the primary API,
 * the RNG is internal to PSA, ctr_drbg is no longer public). On the IDF 6 migration rewrite the PBKDF2 loop with
 * psa_mac_* / psa_key_derivation (PBKDF2-HMAC) and the RNG with psa_generate_random(); the boot self-test
 * (auth_crypto_selftest) and the host KAT tests must stay green. Also re-check bootloader_random_* there. */
#include "auth_crypto.h"
#include <limits.h>
#include <stdbool.h>
#include <string.h>
#include "bootloader_random.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"

/* PBKDF2 of 100k iterations keeps the CPU busy for seconds: give the idle task (task watchdog) and other tasks a tick regularly. */
#define YIELD_EVERY 2048u

void auth_sha256(const uint8_t *in, size_t n, uint8_t out[AUTH_HASH_LEN])
{
    mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), in, n, out);
}

int auth_pbkdf2_sha256(const uint8_t *pw, size_t pw_len, const uint8_t *salt, size_t salt_len, uint32_t iterations,
                       uint8_t *out, size_t out_len)
{
    if (iterations == 0) {
        return -1;
    }
    mbedtls_md_context_t ctx;
    uint8_t u[AUTH_HASH_LEN], t[AUTH_HASH_LEN];   /* secret intermediate values: wiped on every exit */
    memset(u, 0, sizeof(u));
    memset(t, 0, sizeof(t));
    mbedtls_md_init(&ctx);
    int rc = -1;
    if (mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1) != 0 ||
        mbedtls_md_hmac_starts(&ctx, pw, pw_len) != 0) {
        goto done;
    }
    for (uint32_t blk = 1; out_len > 0; blk++) {
        uint8_t be[4] = { (uint8_t)(blk >> 24), (uint8_t)(blk >> 16), (uint8_t)(blk >> 8), (uint8_t)blk };
        if (mbedtls_md_hmac_reset(&ctx) != 0 || mbedtls_md_hmac_update(&ctx, salt, salt_len) != 0 ||
            mbedtls_md_hmac_update(&ctx, be, 4) != 0 || mbedtls_md_hmac_finish(&ctx, u) != 0) {
            goto done;
        }
        memcpy(t, u, sizeof(t));
        for (uint32_t i = 1; i < iterations; i++) {
            if (mbedtls_md_hmac_reset(&ctx) != 0 || mbedtls_md_hmac_update(&ctx, u, sizeof(u)) != 0 ||
                mbedtls_md_hmac_finish(&ctx, u) != 0) {
                goto done;
            }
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
    mbedtls_md_free(&ctx);
    mbedtls_platform_zeroize(u, sizeof(u));
    mbedtls_platform_zeroize(t, sizeof(t));
    return rc;
}

/* ---- random numbers ----
 * esp_fill_random() is only documented as true random while the SAR-ADC entropy source is enabled, which on a chip
 * without radio (ESP32-P4) is not the case once the app runs. So: enable that source ONLY for the one-time DRBG seeding
 * (bootloader_random_enable/disable), and draw everything from the DRBG afterwards. The entropy callback refuses to
 * deliver outside that window, so a (never expected) reseed fails closed instead of quietly using pseudo-random data.
 * bootloader_random_enable() cannot be combined with ADC use: call auth_crypto_init() before anything starts the ADC
 * (docs/AUTH.md, known limitations). */
static mbedtls_ctr_drbg_context s_drbg;
static SemaphoreHandle_t s_drbg_lock;
static bool s_drbg_ok;
static bool s_seeding;

static int entropy_cb(void *ctx, unsigned char *out, size_t n)
{
    (void)ctx;
    if (!s_seeding) {
        return -1;
    }
    esp_fill_random(out, n);
    return 0;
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
    mbedtls_ctr_drbg_init(&s_drbg);
    mbedtls_ctr_drbg_set_reseed_interval(&s_drbg, INT_MAX);   /* we never need (and never allow) a reseed */
    bootloader_random_enable();
    s_seeding = true;
    int rc = mbedtls_ctr_drbg_seed(&s_drbg, entropy_cb, NULL, (const unsigned char *)"ld-auth", 7);
    s_seeding = false;
    bootloader_random_disable();
    s_drbg_ok = rc == 0;
    if (!s_drbg_ok) {
        mbedtls_ctr_drbg_free(&s_drbg);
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
    while (n > 0 && rc == 0) {
        size_t k = n > MBEDTLS_CTR_DRBG_MAX_REQUEST ? MBEDTLS_CTR_DRBG_MAX_REQUEST : n;
        rc = mbedtls_ctr_drbg_random(&s_drbg, buf, k);
        buf += k;
        n -= k;
    }
    xSemaphoreGive(s_drbg_lock);
    return rc == 0 ? 0 : -1;
}
