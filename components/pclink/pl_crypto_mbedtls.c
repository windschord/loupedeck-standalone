/*
 * Firmware backend of the secret-handling primitives of pl_crypto.h: HMAC-SHA256, HKDF-SHA256 and X25519 on top of mbedTLS
 * (hardware SHA, maintained and widely reviewed code). The portable implementations in pl_crypto.c (pl_soft_*) are what
 * the host tests run; pl_crypto_selftest() (RFC 7748 / 4231 / 5869 known answers) runs against THIS backend at boot and the
 * link stays off when it fails, so a build/config mistake cannot silently ship broken crypto.
 *
 * TODO(mbedTLS 4 / ESP-IDF 6, PR #40): this file uses mbedtls_md_hmac(), mbedtls_hkdf() and the mbedtls_ecp_* / mbedtls_mpi_*
 * API of mbedTLS 3.x. mbedTLS 4 (TF-PSA-Crypto) makes PSA the primary API and removes/privatises most of these: port
 * to psa_mac_compute(PSA_ALG_HMAC(PSA_ALG_SHA_256)), psa_key_derivation_* (PSA_ALG_HKDF) and psa_raw_key_agreement(PSA_ALG_ECDH,
 * PSA_ECC_FAMILY_MONTGOMERY, 255 bit) instead; the boot self-test and the host KATs must stay green. The blinding RNG
 * callback below disappears with it (PSA brings its own).
 */
#include <string.h>
#include "esp_random.h"
#include "mbedtls/bignum.h"
#include "mbedtls/ecp.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"
#include "pl_crypto.h"

bool pl_hmac_sha256(const uint8_t *key, size_t klen, const void *msg, size_t n, uint8_t out[PL_SHA256_LEN])
{
    if (mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key, klen, (const unsigned char *)msg, n, out) != 0) {
        memset(out, 0, PL_SHA256_LEN);      /* not a MAC: the caller must abort (sign nothing, accept nothing) */
        return false;
    }
    return true;
}

bool pl_hkdf_sha256(const uint8_t *ikm, size_t ilen, const uint8_t *salt, size_t slen, const uint8_t *info, size_t infolen,
                    uint8_t *out, size_t l)
{
    if (!out || l == 0 || l > PL_SHA256_LEN || infolen > 127) {
        return false;       /* same limits as the portable version */
    }
    return mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), slen ? salt : NULL, slen, ikm, ilen, info, infolen, out, l) == 0;
}

/* Only the blinding of the scalar multiplication (a side-channel countermeasure) needs random numbers here, not a secret:
 * esp_fill_random() is enough, and it keeps the self-test independent of the DRBG being seeded. */
static int blind_rng(void *ctx, unsigned char *buf, size_t n)
{
    (void)ctx;
    esp_fill_random(buf, n);
    return 0;
}

bool pl_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    mbedtls_ecp_group grp;
    mbedtls_ecp_point P, R;
    mbedtls_mpi d;
    uint8_t z[32], u[32], res[32];
    size_t olen = 0;
    bool ok = false;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&P);
    mbedtls_ecp_point_init(&R);
    mbedtls_mpi_init(&d);
    memcpy(z, scalar, 32);
    z[0] &= 248;                                    /* RFC 7748 decodeScalar25519 */
    z[31] = (uint8_t)((z[31] & 127) | 64);
    memcpy(u, point, 32);
    u[31] &= 127;                                   /* the top bit of u is ignored (RFC 7748 5) */
    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_CURVE25519) != 0 || mbedtls_mpi_read_binary_le(&d, z, 32) != 0 ||
        mbedtls_ecp_point_read_binary(&grp, &P, u, 32) != 0 || mbedtls_ecp_mul(&grp, &R, &d, &P, blind_rng, NULL) != 0 ||
        mbedtls_ecp_point_write_binary(&grp, &R, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, res, 32) != 0 || olen != 32) {
        goto done;      /* includes the low-order points: mbedTLS cannot normalise the point at infinity */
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
    mbedtls_platform_zeroize(z, sizeof(z));
    mbedtls_platform_zeroize(u, sizeof(u));
    mbedtls_platform_zeroize(res, sizeof(res));
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&P);
    mbedtls_ecp_point_free(&R);
    mbedtls_ecp_group_free(&grp);
    return ok;
}
