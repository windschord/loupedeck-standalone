/*
 * Firmware backend of the secret-handling primitives of pl_crypto.h: HMAC-SHA256, HKDF-SHA256 and X25519 on top of the PSA
 * Crypto API of mbedTLS 4 / TF-PSA-Crypto (ESP-IDF 6; hardware SHA, maintained and widely reviewed code). The portable
 * implementations in pl_crypto.c (pl_soft_*) are what the host tests run; pl_crypto_selftest() (RFC 7748 / 4231 / 5869 known
 * answers) runs against THIS backend at boot and the link stays off when it fails, so a build/config mistake cannot silently
 * ship broken crypto.
 *
 * The legacy mbedtls_md_hmac / mbedtls_hkdf / mbedtls_ecp_* APIs of mbedTLS 3.x are gone in mbedTLS 4. HMAC is psa_mac_compute
 * (PSA_ALG_HMAC(SHA-256)), X25519 is psa_raw_key_agreement(PSA_ALG_ECDH, Montgomery 255 bit), and the single-block HKDF
 * (RFC 5869: PRK = HMAC(salt, IKM); OKM = HMAC(PRK, info || 0x01)) is composed from HMAC, so it does not depend on PSA's
 * HKDF being compiled in. The PSA scalar multiplication blinds with PSA's own RNG (no callback needed any more).
 */
#include <string.h>
#include "psa/crypto.h"
#include "pl_crypto.h"

static bool hmac_import(const uint8_t *key, size_t klen, psa_key_id_t *id)
{
    static const uint8_t zero = 0;      /* HMAC pads the key with zeros: an empty key is one zero byte (PSA refuses length 0) */
    psa_key_attributes_t at = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&at, PSA_KEY_TYPE_HMAC);
    psa_set_key_usage_flags(&at, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&at, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    bool ok = psa_import_key(&at, klen ? key : &zero, klen ? klen : 1, id) == PSA_SUCCESS;
    psa_reset_key_attributes(&at);
    return ok;
}

bool pl_hmac_sha256(const uint8_t *key, size_t klen, const void *msg, size_t n, uint8_t out[PL_SHA256_LEN])
{
    psa_key_id_t id;
    size_t olen = 0;
    bool ok = psa_crypto_init() == PSA_SUCCESS && hmac_import(key, klen, &id);
    if (ok) {
        ok = psa_mac_compute(id, PSA_ALG_HMAC(PSA_ALG_SHA_256), (const uint8_t *)msg, n, out, PL_SHA256_LEN, &olen) ==
                 PSA_SUCCESS && olen == PL_SHA256_LEN;
        psa_destroy_key(id);
    }
    if (!ok) {
        memset(out, 0, PL_SHA256_LEN);      /* not a MAC: the caller must abort (sign nothing, accept nothing) */
    }
    return ok;
}

bool pl_hkdf_sha256(const uint8_t *ikm, size_t ilen, const uint8_t *salt, size_t slen, const uint8_t *info, size_t infolen,
                    uint8_t *out, size_t l)
{
    if (!out || l == 0 || l > PL_SHA256_LEN || infolen > 127) {
        return false;       /* same limits as the portable version */
    }
    uint8_t zero_salt[PL_SHA256_LEN] = { 0 };
    uint8_t prk[PL_SHA256_LEN], t[PL_SHA256_LEN], buf[127 + 1];
    bool ok = false;
    if (!pl_hmac_sha256(slen ? salt : zero_salt, slen ? slen : sizeof(zero_salt), ikm, ilen, prk)) {      /* RFC 5869 2.2 */
        goto done;
    }
    if (infolen) {
        memcpy(buf, info, infolen);
    }
    buf[infolen] = 0x01;                                                                                /* RFC 5869 2.3, T(1) */
    if (!pl_hmac_sha256(prk, sizeof(prk), buf, infolen + 1, t)) {
        goto done;
    }
    memcpy(out, t, l);
    ok = true;
done:
    pl_wipe(prk, sizeof(prk));
    pl_wipe(t, sizeof(t));
    return ok;
}

bool pl_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    uint8_t z[32], u[32], res[32];
    size_t olen = 0;
    bool ok = false;
    psa_key_id_t id = PSA_KEY_ID_NULL;
    memcpy(z, scalar, 32);
    z[0] &= 248;                                    /* RFC 7748 decodeScalar25519 */
    z[31] = (uint8_t)((z[31] & 127) | 64);
    memcpy(u, point, 32);
    u[31] &= 127;                                   /* the top bit of u is ignored (RFC 7748 5) */
    psa_key_attributes_t at = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&at, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_MONTGOMERY));
    psa_set_key_bits(&at, 255);
    psa_set_key_usage_flags(&at, PSA_KEY_USAGE_DERIVE);
    psa_set_key_algorithm(&at, PSA_ALG_ECDH);
    if (psa_crypto_init() != PSA_SUCCESS || psa_import_key(&at, z, sizeof(z), &id) != PSA_SUCCESS ||
        psa_raw_key_agreement(PSA_ALG_ECDH, id, u, sizeof(u), res, sizeof(res), &olen) != PSA_SUCCESS || olen != 32) {
        goto done;      /* includes the low-order points when the backend rejects them */
    }
    uint8_t acc = 0;
    for (int i = 0; i < 32; i++) {
        acc |= res[i];
    }
    ok = acc != 0;      /* all-zero shared secret = low-order input (RFC 7748 6.1): reject explicitly as well */
    memcpy(out, res, 32);
done:
    if (!ok) {
        memset(out, 0, 32);
    }
    if (id != PSA_KEY_ID_NULL) {
        psa_destroy_key(id);
    }
    psa_reset_key_attributes(&at);
    pl_wipe(z, sizeof(z));
    pl_wipe(u, sizeof(u));
    pl_wipe(res, sizeof(res));
    return ok;
}
