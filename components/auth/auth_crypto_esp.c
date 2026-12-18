/* Firmware backend of auth_crypto.h: mbedTLS (SHA-256, HMAC) and the hardware RNG. */
#include "auth_crypto.h"
#include <string.h>
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/md.h"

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
    mbedtls_md_init(&ctx);
    int rc = -1;
    if (mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1) != 0 ||
        mbedtls_md_hmac_starts(&ctx, pw, pw_len) != 0) {
        goto done;
    }
    for (uint32_t blk = 1; out_len > 0; blk++) {
        uint8_t be[4] = { (uint8_t)(blk >> 24), (uint8_t)(blk >> 16), (uint8_t)(blk >> 8), (uint8_t)blk };
        uint8_t u[AUTH_HASH_LEN], t[AUTH_HASH_LEN];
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
    return rc;
}

int auth_random(uint8_t *buf, size_t n)
{
    esp_fill_random(buf, n);
    return 0;
}
