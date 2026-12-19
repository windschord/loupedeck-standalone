/*
 * Settings backup: the part that has to run on the device (docs/BACKUP.md).
 *
 * The backup file itself (config, scripts, icons) is assembled by the Web UI from the existing APIs. Only the integration
 * credentials (OAuth client id + refresh token per service) are handled here, because they exist only on the device and the
 * browser cannot encrypt them: the Web UI is served over plain HTTP, where crypto.subtle is not available.
 *
 *   plain      {"encrypted":false,"services":{"spotify":{"client_id":"...","refresh_token":"..."}}}
 *   encrypted  {"encrypted":true,"alg":"PBKDF2-HMAC-SHA256+AES-256-GCM","iter":100000,"salt":b64,"iv":b64,"ct":b64,"tag":b64}
 *              ct = AES-256-GCM(key = PBKDF2-HMAC-SHA256(passphrase, salt, iter), iv, aad = BK_AAD) of {"services":{...}}
 *
 * Pure logic (base64, JSON shaping, envelope parse / build, passphrase policy) is in backup_core.c and host tested
 * (components/backup/test). The AES-GCM primitive is behind bk_aes256gcm_seal/open: backup_crypto_esp.c (PSA Crypto) on the
 * firmware, test/aead_host.c on the host. PBKDF2 and random bytes come from the auth component (auth_crypto.h).
 * Nothing here logs or keeps a secret: callers must wipe what they pass in / get out (bk_wipe).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "svc_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BK_ALG "PBKDF2-HMAC-SHA256+AES-256-GCM"
#define BK_AAD "loupedeck-standalone-backup/v1"   /* authenticated header: binds the ciphertext to this format */
#define BK_KEY_LEN 32
#define BK_SALT_LEN 16
#define BK_IV_LEN 12
#define BK_TAG_LEN 16
#define BK_ITER_DEFAULT 100000u   /* same cost as the login hash (docs/AUTH.md): the device is the only one that derives the key */
#define BK_ITER_MIN 10000u        /* accepted range when reading a file: below = too weak, above = would block the web server */
#define BK_ITER_MAX 300000u
#define BK_PASS_MIN 8             /* bytes */
#define BK_PASS_MAX 128
#define BK_CT_MAX 8192            /* longest accepted ciphertext (6 services x ~1 KB of credentials fit easily) */
#define BK_MAX_SERVICES SVC_MAX_SERVICES

typedef enum {
    BK_OK = 0,
    BK_E_ARG = -1,          /* bad argument / buffer too small */
    BK_E_FORMAT = -2,       /* not a valid envelope / credentials object */
    BK_E_PASSPHRASE = -3,   /* passphrase missing or against the policy */
    BK_E_AUTH = -4,         /* wrong passphrase or modified data (GCM tag mismatch) */
    BK_E_CRYPTO = -5,       /* the crypto backend failed (PBKDF2 / AES / random) */
    BK_E_NOMEM = -6,
} bk_err_t;

/** One service's credentials. service = registry id ([a-z0-9_]{1,11}). */
typedef struct {
    char service[SVC_SERVICE_ID_MAX + 1];
    svc_secrets_t sec;
} bk_secret_t;

/** Overwrite memory in a way the compiler does not drop. */
void bk_wipe(void *p, size_t n);

/** 0, or BK_E_PASSPHRASE with err = Japanese reason: 8..128 bytes of UTF-8, no control characters. NULL = missing. */
int bk_passphrase_check(const char *pass, char *err, size_t err_len);

/* ---- base64 (RFC 4648 standard alphabet, padded; decoding is strict: no blanks, no URL alphabet, canonical padding) ---- */
size_t bk_b64_encoded_len(size_t n);                                       /* without the NUL */
int bk_b64_encode(const uint8_t *in, size_t n, char *out, size_t cap);     /* length (NUL added) or -1 */
int bk_b64_decode(const char *in, size_t n, uint8_t *out, size_t cap);     /* decoded length or -1 */

/* ---- credentials <-> JSON ---- */
/** {"<service>":{"client_id":"..","refresh_token":".."}, ...}  (the "services" object). NULL on no memory. */
cJSON *bk_services_to_json(const bk_secret_t *v, size_t n);
/** Parse + validate a "services" object (ids, string types, svc_secrets_check per entry, at most BK_MAX_SERVICES). */
int bk_services_from_json(const cJSON *services, bk_secret_t *out, size_t max, size_t *n, char *err, size_t err_len);

/* ---- the envelope ---- */
/** Build the answer of POST /api/backup/secrets. pass == NULL: plain; else the encrypted envelope with `iter` iterations
 *  (0 = BK_ITER_DEFAULT; the passphrase must satisfy bk_passphrase_check). *rc gets BK_OK or the reason when NULL is returned. */
cJSON *bk_secrets_export(const bk_secret_t *v, size_t n, const char *pass, uint32_t iter, int *rc);
/** Read a plain or encrypted envelope. For an encrypted one pass is required (BK_E_PASSPHRASE when NULL / empty, BK_E_AUTH when it
 *  is wrong or the data was modified). err: Japanese reason for the user. */
int bk_secrets_import(const cJSON *env, const char *pass, bk_secret_t *out, size_t max, size_t *n, char *err, size_t err_len);

/* ---- AES-256-GCM backend (firmware: PSA Crypto; host tests: a small reference implementation) ---- */
/** ct = n bytes (same as pt), tag = 16 bytes. 0 or BK_E_CRYPTO. */
int bk_aes256gcm_seal(const uint8_t key[BK_KEY_LEN], const uint8_t iv[BK_IV_LEN], const uint8_t *aad, size_t aad_len,
                      const uint8_t *pt, size_t n, uint8_t *ct, uint8_t tag[BK_TAG_LEN]);
/** 0, BK_E_AUTH (tag mismatch; nothing useful is written to pt) or BK_E_CRYPTO. */
int bk_aes256gcm_open(const uint8_t key[BK_KEY_LEN], const uint8_t iv[BK_IV_LEN], const uint8_t *aad, size_t aad_len,
                      const uint8_t *ct, size_t n, const uint8_t tag[BK_TAG_LEN], uint8_t *pt);

#ifdef __cplusplus
}
#endif
