/* Firmware backend of the AES-256-GCM primitive of the settings backup: PSA Crypto (mbedTLS 4 / ESP-IDF 6), same API family as
 * components/auth/auth_crypto_esp.c. Output of psa_aead_encrypt is ciphertext || tag (16 bytes). */
#include <stdlib.h>
#include <string.h>
#include "backup.h"
#include "psa/crypto.h"

static int import_key(const uint8_t key[BK_KEY_LEN], psa_key_usage_t usage, psa_key_id_t *id)
{
    if (psa_crypto_init() != PSA_SUCCESS) {
        return BK_E_CRYPTO;
    }
    psa_key_attributes_t at = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&at, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&at, 256);
    psa_set_key_usage_flags(&at, usage);
    psa_set_key_algorithm(&at, PSA_ALG_GCM);
    int rc = psa_import_key(&at, key, BK_KEY_LEN, id) == PSA_SUCCESS ? BK_OK : BK_E_CRYPTO;
    psa_reset_key_attributes(&at);
    return rc;
}

int bk_aes256gcm_seal(const uint8_t key[BK_KEY_LEN], const uint8_t iv[BK_IV_LEN], const uint8_t *aad, size_t aad_len,
                      const uint8_t *pt, size_t n, uint8_t *ct, uint8_t tag[BK_TAG_LEN])
{
    psa_key_id_t id;
    if (import_key(key, PSA_KEY_USAGE_ENCRYPT, &id) != BK_OK) {
        return BK_E_CRYPTO;
    }
    uint8_t *buf = malloc(n + BK_TAG_LEN);
    size_t ol = 0;
    int rc = BK_E_CRYPTO;
    if (buf && psa_aead_encrypt(id, PSA_ALG_GCM, iv, BK_IV_LEN, aad, aad_len, pt, n, buf, n + BK_TAG_LEN, &ol) == PSA_SUCCESS &&
        ol == n + BK_TAG_LEN) {
        memcpy(ct, buf, n);
        memcpy(tag, buf + n, BK_TAG_LEN);
        rc = BK_OK;
    }
    free(buf);
    psa_destroy_key(id);
    return rc;
}

int bk_aes256gcm_open(const uint8_t key[BK_KEY_LEN], const uint8_t iv[BK_IV_LEN], const uint8_t *aad, size_t aad_len,
                      const uint8_t *ct, size_t n, const uint8_t tag[BK_TAG_LEN], uint8_t *pt)
{
    psa_key_id_t id;
    if (import_key(key, PSA_KEY_USAGE_DECRYPT, &id) != BK_OK) {
        return BK_E_CRYPTO;
    }
    uint8_t *in = malloc(n + BK_TAG_LEN);
    uint8_t *out = malloc(n ? n : 1);
    size_t ol = 0;
    int rc = BK_E_CRYPTO;
    if (in && out) {
        memcpy(in, ct, n);
        memcpy(in + n, tag, BK_TAG_LEN);
        psa_status_t st = psa_aead_decrypt(id, PSA_ALG_GCM, iv, BK_IV_LEN, aad, aad_len, in, n + BK_TAG_LEN, out, n ? n : 1, &ol);
        if (st == PSA_SUCCESS && ol == n) {
            memcpy(pt, out, n);
            rc = BK_OK;
        } else if (st == PSA_ERROR_INVALID_SIGNATURE) {
            rc = BK_E_AUTH;
        }
    }
    if (out) {
        bk_wipe(out, n ? n : 1);
    }
    free(in);
    free(out);
    psa_destroy_key(id);
    return rc;
}
