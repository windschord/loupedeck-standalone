/*
 * Host tests for components/backup (backup_core.c): base64, passphrase policy, credentials JSON, the plain / encrypted envelope.
 * The AES-256-GCM backend is the host reference implementation (aead_host.c), checked here against OpenSSL / Python
 * `cryptography` known answers; the envelope is also checked against one produced by an independent implementation.
 * Run with -Wall -Wextra -Werror (+ ASan/UBSan in CI).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "backup.h"
#include "auth_crypto.h"

static int g_fail, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int hexval(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }
static size_t unhex(const char *h, uint8_t *o)
{
    size_t n = strlen(h) / 2;
    for (size_t i = 0; i < n; i++) {
        o[i] = (uint8_t)(hexval(h[2 * i]) * 16 + hexval(h[2 * i + 1]));
    }
    return n;
}

static void test_b64(void)
{
    static const struct { const char *in, *out; } v[] = { { "", "" }, { "f", "Zg==" }, { "fo", "Zm8=" }, { "foo", "Zm9v" },
                                                          { "foob", "Zm9vYg==" }, { "fooba", "Zm9vYmE=" }, { "foobar", "Zm9vYmFy" } };
    char o[32];
    uint8_t d[32];
    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        int n = bk_b64_encode((const uint8_t *)v[i].in, strlen(v[i].in), o, sizeof(o));
        CHECK(n == (int)strlen(v[i].out) && !strcmp(o, v[i].out), "enc %s -> %s", v[i].in, o);
        CHECK(bk_b64_encoded_len(strlen(v[i].in)) == strlen(v[i].out), "len");
        int m = bk_b64_decode(v[i].out, strlen(v[i].out), d, sizeof(d));
        CHECK(m == (int)strlen(v[i].in) && !memcmp(d, v[i].in, (size_t)m), "dec %s", v[i].out);
    }
    uint8_t all[256], back[256];
    char big[400];
    for (int i = 0; i < 256; i++) {
        all[i] = (uint8_t)i;
    }
    CHECK(bk_b64_encode(all, 256, big, sizeof(big)) == 344 && bk_b64_decode(big, 344, back, sizeof(back)) == 256 &&
          !memcmp(all, back, 256), "all byte values");
    CHECK(strstr(big, "+") && strstr(big, "/"), "standard alphabet");
    CHECK(bk_b64_encode(all, 256, big, 344) == -1, "enc cap (no room for NUL)");
    CHECK(bk_b64_encode(NULL, 1, o, sizeof(o)) == -1 && bk_b64_encode(NULL, 0, o, sizeof(o)) == 0, "enc args");
    /* strict decoding */
    CHECK(bk_b64_decode("Zm9", 3, d, sizeof(d)) == -1, "length not a multiple of 4");
    CHECK(bk_b64_decode("Zm9v ", 5, d, sizeof(d)) == -1 && bk_b64_decode("Zm 9", 4, d, sizeof(d)) == -1, "blanks");
    CHECK(bk_b64_decode("Zm9v\n", 5, d, sizeof(d)) == -1, "newline");
    CHECK(bk_b64_decode("Zm-_", 4, d, sizeof(d)) == -1, "url alphabet");
    CHECK(bk_b64_decode("Z===", 4, d, sizeof(d)) == -1, "3 pads");
    CHECK(bk_b64_decode("Zg=a", 4, d, sizeof(d)) == -1, "pad then data");
    CHECK(bk_b64_decode("Zh==", 4, d, sizeof(d)) == -1 && bk_b64_decode("Zm9=", 4, d, sizeof(d)) == -1, "non-canonical trailing bits");
    CHECK(bk_b64_decode("Zg==Zg==", 8, d, sizeof(d)) == -1, "padding in the middle");
    CHECK(bk_b64_decode("Zm9vYmFy", 8, d, 5) == -1, "dest too small");
    CHECK(bk_b64_decode("Zm9vYmFy", 8, d, 6) == 6, "dest exact");
    CHECK(bk_b64_decode(NULL, 0, d, 1) == -1 && bk_b64_decode("", 0, d, 1) == 0, "args");
}

static void test_passphrase(void)
{
    char err[128] = "";
    CHECK(bk_passphrase_check("12345678", err, sizeof(err)) == BK_OK, "8 bytes ok");
    CHECK(bk_passphrase_check("1234567", err, sizeof(err)) == BK_E_PASSPHRASE && err[0], "7 bytes: %s", err);
    CHECK(bk_passphrase_check(NULL, err, sizeof(err)) == BK_E_PASSPHRASE && bk_passphrase_check("", NULL, 0) == BK_E_PASSPHRASE, "missing");
    char p[200];
    memset(p, 'a', 128);
    p[128] = 0;
    CHECK(bk_passphrase_check(p, err, sizeof(err)) == BK_OK, "128 ok");
    p[128] = 'a';
    p[129] = 0;
    CHECK(bk_passphrase_check(p, err, sizeof(err)) == BK_E_PASSPHRASE, "129 rejected");
    CHECK(bk_passphrase_check("abcd\x01" "efgh", err, sizeof(err)) == BK_E_PASSPHRASE && bk_passphrase_check("abcdefgh\x7f", NULL, 0) == BK_E_PASSPHRASE, "control chars");
    CHECK(bk_passphrase_check("pass word 123", err, sizeof(err)) == BK_OK && bk_passphrase_check("パスフレーズ", err, sizeof(err)) == BK_OK, "blanks and UTF-8 ok");
}

static bk_secret_t mk(const char *svc, const char *cid, const char *rt)
{
    bk_secret_t s;
    memset(&s, 0, sizeof(s));
    strcpy(s.service, svc);
    strcpy(s.sec.client_id, cid);
    strcpy(s.sec.refresh_token, rt);
    return s;
}

static void test_services_json(void)
{
    bk_secret_t in[2] = { mk("spotify", "abcdefgh12", "AQ+rt/=="), mk("other_1", "ZZZZZZZZ99", "") };
    cJSON *j = bk_services_to_json(in, 2);
    CHECK(j && cJSON_GetArraySize(j) == 2, "to json");
    char *t = cJSON_PrintUnformatted(j);
    CHECK(t && !strcmp(t, "{\"spotify\":{\"client_id\":\"abcdefgh12\",\"refresh_token\":\"AQ+rt/==\"},\"other_1\":{\"client_id\":\"ZZZZZZZZ99\",\"refresh_token\":\"\"}}"),
          "shape: %s", t ? t : "(null)");
    free(t);
    bk_secret_t out[BK_MAX_SERVICES];
    size_t n = 99;
    char err[128] = "";
    CHECK(bk_services_from_json(j, out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_OK && n == 2 &&
          !strcmp(out[0].service, "spotify") && !strcmp(out[0].sec.refresh_token, "AQ+rt/==") && !strcmp(out[1].sec.client_id, "ZZZZZZZZ99") &&
          out[1].sec.refresh_token[0] == 0, "from json");
    cJSON_Delete(j);
    j = bk_services_to_json(NULL, 0);
    CHECK(j != NULL && cJSON_GetArraySize(j) == 0, "empty list is {}");
    cJSON_Delete(j);

    /* a missing refresh_token means "not linked" */
    j = cJSON_Parse("{\"spotify\":{\"client_id\":\"abcdefgh12\"}}");
    CHECK(bk_services_from_json(j, out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_OK && n == 1 && !out[0].sec.refresh_token[0], "no token");
    cJSON_Delete(j);
    static const char *const bad[] = {
        "[]", "{\"spotify\":1}", "{\"spotify\":{}}", "{\"spotify\":{\"client_id\":5}}", "{\"spotify\":{\"client_id\":\"abcdefgh12\",\"refresh_token\":5}}",
        "{\"Spotify\":{\"client_id\":\"abcdefgh12\"}}", "{\"\":{\"client_id\":\"abcdefgh12\"}}", "{\"abcdefghijkl\":{\"client_id\":\"abcdefgh12\"}}",
        "{\"spotify\":{\"client_id\":\"short\"}}", "{\"spotify\":{\"client_id\":\"\",\"refresh_token\":\"tok\"}}",
        "{\"spotify\":{\"client_id\":\"abcdefgh12\",\"refresh_token\":\"has blank\"}}",
        "{\"a\":{\"client_id\":\"abcdefgh12\"},\"b\":{\"client_id\":\"abcdefgh12\"},\"c\":{\"client_id\":\"abcdefgh12\"},\"d\":{\"client_id\":\"abcdefgh12\"},\"e\":{\"client_id\":\"abcdefgh12\"},\"f\":{\"client_id\":\"abcdefgh12\"},\"g\":{\"client_id\":\"abcdefgh12\"}}",
        "{\"a\":{\"client_id\":\"abcdefgh12\"},\"a\":{\"client_id\":\"abcdefgh12\"}}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        j = cJSON_Parse(bad[i]);
        err[0] = 0;
        int rc = bk_services_from_json(j, out, BK_MAX_SERVICES, &n, err, sizeof(err));
        CHECK(rc == BK_E_FORMAT && n == 0 && err[0], "bad services #%zu: %s", i, bad[i]);
        cJSON_Delete(j);
    }
    char longrt[600];
    memset(longrt, 'a', sizeof(longrt) - 1);
    longrt[sizeof(longrt) - 1] = 0;
    char doc[800];
    snprintf(doc, sizeof(doc), "{\"spotify\":{\"client_id\":\"abcdefgh12\",\"refresh_token\":\"%s\"}}", longrt);
    j = cJSON_Parse(doc);
    CHECK(bk_services_from_json(j, out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_E_FORMAT, "token too long");
    cJSON_Delete(j);
    j = cJSON_Parse("{\"a\":{\"client_id\":\"abcdefgh12\"},\"b\":{\"client_id\":\"abcdefgh12\"}}");
    CHECK(bk_services_from_json(j, out, 1, &n, err, sizeof(err)) == BK_E_FORMAT, "more than the caller's room");
    CHECK(bk_services_from_json(j, NULL, 1, &n, err, sizeof(err)) == BK_E_FORMAT && bk_services_from_json(NULL, out, 1, &n, NULL, 0) == BK_E_FORMAT, "null args");
    cJSON_Delete(j);
}

static void test_aead_vectors(void)
{
    uint8_t key[32], iv[12], ct[256], tag[16], pt[256], exp[256], exptag[16];
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)i;
    for (int i = 0; i < 12; i++) iv[i] = (uint8_t)i;
    const char *aad = BK_AAD;
    const char *msg = "{\"services\":{\"spotify\":{\"client_id\":\"abcdefgh12\",\"refresh_token\":\"AQ+rt/==\"}}}";
    size_t n = strlen(msg), en = unhex("3c20a57eb793ab78e832b5b1cacb0b1deca2ee52895965071a0489ec780774ed68748cc68da070fb10c1198ae0b61a1ac27b12e83ca4c6a957c85e7673869bccca1e872bf8a3524e2169881392f2", exp);
    unhex("78f4dcffbe7a83d55cc0d0be71578a8b", exptag);
    CHECK(en == n, "vector length");
    CHECK(bk_aes256gcm_seal(key, iv, (const uint8_t *)aad, strlen(aad), (const uint8_t *)msg, n, ct, tag) == 0 && !memcmp(ct, exp, n) && !memcmp(tag, exptag, 16),
          "AES-256-GCM known answer (Python cryptography)");
    CHECK(bk_aes256gcm_open(key, iv, (const uint8_t *)aad, strlen(aad), ct, n, tag, pt) == 0 && !memcmp(pt, msg, n), "open");
    tag[3] ^= 1;
    CHECK(bk_aes256gcm_open(key, iv, (const uint8_t *)aad, strlen(aad), ct, n, tag, pt) == BK_E_AUTH, "tag bit flip");
    tag[3] ^= 1;
    ct[5] ^= 0x40;
    CHECK(bk_aes256gcm_open(key, iv, (const uint8_t *)aad, strlen(aad), ct, n, tag, pt) == BK_E_AUTH, "ciphertext bit flip");
    ct[5] ^= 0x40;
    CHECK(bk_aes256gcm_open(key, iv, (const uint8_t *)"x", 1, ct, n, tag, pt) == BK_E_AUTH, "other AAD");
    iv[0] ^= 1;
    CHECK(bk_aes256gcm_open(key, iv, (const uint8_t *)aad, strlen(aad), ct, n, tag, pt) == BK_E_AUTH, "other IV");
    iv[0] ^= 1;
    /* empty message, no AAD: the tag alone */
    uint8_t et[16], eexp[16];
    unhex("f4c2db1dc38805a37b92171c5d0a81cc", eexp);
    CHECK(bk_aes256gcm_seal(key, iv, NULL, 0, NULL, 0, NULL, et) == 0 && !memcmp(et, eexp, 16), "empty message tag (Python cryptography)");
}

static const char KAT_ENV[] =
    "{\"encrypted\":true,\"alg\":\"PBKDF2-HMAC-SHA256+AES-256-GCM\",\"iter\":10000,\"salt\":\"AAECAwQFBgcICQoLDA0ODw==\",\"iv\":\"ZGVmZ2hpamtsbW5v\","
    "\"ct\":\"fpufLLZoEL+c8df4RQ05XJ7WyZ1T0QkKP7DfWeGqobMgG8pI7PdSJ/rmKfKoNKM7+Id1la6pZJTMnw3j5KPfW2Tmws4dCESuXbSvOAkt\",\"tag\":\"ngi/gvZp5WIyUa0gSDgExg==\"}";

static void test_envelope(void)
{
    char err[128] = "";
    bk_secret_t out[BK_MAX_SERVICES];
    size_t n = 0;
    /* produced by Python (hashlib.pbkdf2_hmac + cryptography AESGCM): the format is interoperable */
    cJSON *env = cJSON_Parse(KAT_ENV);
    CHECK(bk_secrets_import(env, "パスフレーズ-1234", out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_OK && n == 1 &&
          !strcmp(out[0].service, "spotify") && !strcmp(out[0].sec.client_id, "abcdefgh12") && !strcmp(out[0].sec.refresh_token, "AQ+rt/=="),
          "independent implementation's envelope opens: %s", err);
    CHECK(bk_secrets_import(env, "パスフレーズ-1235", out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_E_AUTH && n == 0 && err[0], "wrong passphrase: %s", err);
    CHECK(bk_secrets_import(env, NULL, out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_E_PASSPHRASE, "passphrase missing");
    CHECK(bk_secrets_import(env, "", out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_E_PASSPHRASE, "passphrase empty");
    cJSON_Delete(env);

    /* every field is covered by the tag (or by the key derivation): any change must fail, never open */
    static const char *const fields[] = { "salt", "iv", "ct", "tag" };
    for (size_t f = 0; f < 4; f++) {
        env = cJSON_Parse(KAT_ENV);
        cJSON *it = cJSON_GetObjectItem(env, fields[f]);
        char *s = it->valuestring;
        s[0] = s[0] == 'A' ? 'B' : 'A';   /* first char: changes real bits for every field here */
        int rc = bk_secrets_import(env, "パスフレーズ-1234", out, BK_MAX_SERVICES, &n, err, sizeof(err));
        CHECK(rc == BK_E_AUTH && n == 0, "tampered %s -> %d", fields[f], rc);
        cJSON_Delete(env);
    }
    env = cJSON_Parse(KAT_ENV);
    cJSON_GetObjectItem(env, "iter")->valuedouble = 10001;
    CHECK(bk_secrets_import(env, "パスフレーズ-1234", out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_E_AUTH, "tampered iter");
    cJSON_Delete(env);

    /* malformed envelopes */
    static const char *const bad[] = {
        "[]", "{}", "{\"encrypted\":\"yes\"}", "{\"encrypted\":false}", "{\"encrypted\":false,\"services\":[]}",
        "{\"encrypted\":true}",
        "{\"encrypted\":true,\"alg\":\"AES-128-CBC\",\"iter\":10000,\"salt\":\"AAECAwQFBgcICQoLDA0ODw==\",\"iv\":\"ZGVmZ2hpamtsbW5v\",\"ct\":\"AAAA\",\"tag\":\"ngi/gvZp5WIyUa0gSDgExg==\"}",
        "{\"encrypted\":true,\"alg\":\"PBKDF2-HMAC-SHA256+AES-256-GCM\",\"iter\":9999,\"salt\":\"AAECAwQFBgcICQoLDA0ODw==\",\"iv\":\"ZGVmZ2hpamtsbW5v\",\"ct\":\"AAAA\",\"tag\":\"ngi/gvZp5WIyUa0gSDgExg==\"}",
        "{\"encrypted\":true,\"alg\":\"PBKDF2-HMAC-SHA256+AES-256-GCM\",\"iter\":300001,\"salt\":\"AAECAwQFBgcICQoLDA0ODw==\",\"iv\":\"ZGVmZ2hpamtsbW5v\",\"ct\":\"AAAA\",\"tag\":\"ngi/gvZp5WIyUa0gSDgExg==\"}",
        "{\"encrypted\":true,\"alg\":\"PBKDF2-HMAC-SHA256+AES-256-GCM\",\"iter\":12345.5,\"salt\":\"AAECAwQFBgcICQoLDA0ODw==\",\"iv\":\"ZGVmZ2hpamtsbW5v\",\"ct\":\"AAAA\",\"tag\":\"ngi/gvZp5WIyUa0gSDgExg==\"}",
        "{\"encrypted\":true,\"alg\":\"PBKDF2-HMAC-SHA256+AES-256-GCM\",\"iter\":\"10000\",\"salt\":\"AAECAwQFBgcICQoLDA0ODw==\",\"iv\":\"ZGVmZ2hpamtsbW5v\",\"ct\":\"AAAA\",\"tag\":\"ngi/gvZp5WIyUa0gSDgExg==\"}",
        "{\"encrypted\":true,\"alg\":\"PBKDF2-HMAC-SHA256+AES-256-GCM\",\"iter\":10000,\"salt\":\"AAECAwQFBgcICQoLDA0=\",\"iv\":\"ZGVmZ2hpamtsbW5v\",\"ct\":\"AAAA\",\"tag\":\"ngi/gvZp5WIyUa0gSDgExg==\"}",
        "{\"encrypted\":true,\"alg\":\"PBKDF2-HMAC-SHA256+AES-256-GCM\",\"iter\":10000,\"salt\":\"AAECAwQFBgcICQoLDA0ODw==\",\"iv\":\"ZGVmZ2hp\",\"ct\":\"AAAA\",\"tag\":\"ngi/gvZp5WIyUa0gSDgExg==\"}",
        "{\"encrypted\":true,\"alg\":\"PBKDF2-HMAC-SHA256+AES-256-GCM\",\"iter\":10000,\"salt\":\"AAECAwQFBgcICQoLDA0ODw==\",\"iv\":\"ZGVmZ2hpamtsbW5v\",\"ct\":\"AAAA\",\"tag\":\"ngi/gvZp5W==\"}",
        "{\"encrypted\":true,\"alg\":\"PBKDF2-HMAC-SHA256+AES-256-GCM\",\"iter\":10000,\"salt\":\"AAECAwQFBgcICQoLDA0ODw==\",\"iv\":\"ZGVmZ2hpamtsbW5v\",\"ct\":\"\",\"tag\":\"ngi/gvZp5WIyUa0gSDgExg==\"}",
        "{\"encrypted\":true,\"alg\":\"PBKDF2-HMAC-SHA256+AES-256-GCM\",\"iter\":10000,\"salt\":\"AAECAwQFBgcICQoLDA0ODw==\",\"iv\":\"ZGVmZ2hpamtsbW5v\",\"ct\":\"A!AA\",\"tag\":\"ngi/gvZp5WIyUa0gSDgExg==\"}",
        "{\"encrypted\":true,\"alg\":\"PBKDF2-HMAC-SHA256+AES-256-GCM\",\"iter\":10000,\"salt\":\"AAECAwQFBgcICQoLDA0ODw==\",\"iv\":\"ZGVmZ2hpamtsbW5v\",\"ct\":5,\"tag\":\"ngi/gvZp5WIyUa0gSDgExg==\"}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        env = cJSON_Parse(bad[i]);
        err[0] = 0;
        int rc = bk_secrets_import(env, "パスフレーズ-1234", out, BK_MAX_SERVICES, &n, err, sizeof(err));
        CHECK(rc == BK_E_FORMAT && n == 0 && err[0], "malformed #%zu -> %d: %s", i, rc, bad[i]);
        cJSON_Delete(env);
    }
    CHECK(bk_secrets_import(NULL, "x", out, 1, &n, err, sizeof(err)) == BK_E_FORMAT && bk_secrets_import(NULL, "x", NULL, 1, NULL, NULL, 0) == BK_E_FORMAT, "null env / args");
    /* ciphertext larger than BK_CT_MAX */
    {
        size_t big = BK_CT_MAX + 3;   /* decodes to > BK_CT_MAX bytes */
        char *b = malloc(bk_b64_encoded_len(big) + 1);
        uint8_t *z = calloc(big, 1);
        bk_b64_encode(z, big, b, bk_b64_encoded_len(big) + 1);
        cJSON *e2 = cJSON_Parse(KAT_ENV);
        cJSON_ReplaceItemInObject(e2, "ct", cJSON_CreateString(b));
        CHECK(bk_secrets_import(e2, "パスフレーズ-1234", out, 1, &n, err, sizeof(err)) == BK_E_FORMAT, "ct larger than the limit");
        cJSON_Delete(e2);
        free(b);
        free(z);
    }
    /* plain envelope */
    env = cJSON_Parse("{\"encrypted\":false,\"services\":{\"spotify\":{\"client_id\":\"abcdefgh12\",\"refresh_token\":\"tok\"}}}");
    CHECK(bk_secrets_import(env, NULL, out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_OK && n == 1 && !strcmp(out[0].sec.refresh_token, "tok"), "plain import needs no passphrase");
    CHECK(bk_secrets_import(env, "ignored-passphrase", out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_OK && n == 1, "passphrase ignored for plain");
    cJSON_Delete(env);
}

static void test_roundtrip(void)
{
    bk_secret_t in[3] = { mk("spotify", "abcdefgh12", "AQ+rt/==-_.~0123456789"), mk("other_1", "ZZZZZZZZ99", ""), mk("x", "0123456789abcdef", "t") };
    bk_secret_t out[BK_MAX_SERVICES];
    size_t n = 0;
    char err[128];
    int rc = 99;

    cJSON *pl = bk_secrets_export(in, 3, NULL, 0, &rc);
    CHECK(pl && rc == BK_OK && cJSON_IsFalse(cJSON_GetObjectItem(pl, "encrypted")), "plain export");
    CHECK(bk_secrets_import(pl, NULL, out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_OK && n == 3 && !memcmp(&out[0], &in[0], sizeof(in[0])) &&
          !memcmp(&out[2], &in[2], sizeof(in[2])), "plain round trip");
    cJSON_Delete(pl);

    cJSON *en = bk_secrets_export(in, 3, "correct horse battery", 0, &rc);
    CHECK(en && rc == BK_OK, "encrypted export");
    char *txt = en ? cJSON_PrintUnformatted(en) : NULL;
    CHECK(txt && !strstr(txt, "abcdefgh12") && !strstr(txt, "AQ+rt") && !strstr(txt, "spotify") && !strstr(txt, "refresh_token"), "no plaintext in the envelope");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(en, "encrypted")) && !strcmp(cJSON_GetObjectItem(en, "alg")->valuestring, BK_ALG) &&
          cJSON_GetObjectItem(en, "iter")->valuedouble == BK_ITER_DEFAULT, "header fields");
    uint8_t b[64];
    CHECK(bk_b64_decode(cJSON_GetObjectItem(en, "salt")->valuestring, strlen(cJSON_GetObjectItem(en, "salt")->valuestring), b, sizeof(b)) == BK_SALT_LEN &&
          bk_b64_decode(cJSON_GetObjectItem(en, "iv")->valuestring, strlen(cJSON_GetObjectItem(en, "iv")->valuestring), b, sizeof(b)) == BK_IV_LEN &&
          bk_b64_decode(cJSON_GetObjectItem(en, "tag")->valuestring, strlen(cJSON_GetObjectItem(en, "tag")->valuestring), b, sizeof(b)) == BK_TAG_LEN, "salt/iv/tag sizes");
    n = 0;
    CHECK(bk_secrets_import(en, "correct horse battery", out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_OK && n == 3 && !memcmp(&out[0], &in[0], sizeof(in[0])), "encrypted round trip");
    CHECK(bk_secrets_import(en, "correct horse batterY", out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_E_AUTH, "wrong passphrase");
    /* the same data exported twice never repeats salt / iv / ciphertext */
    cJSON *en2 = bk_secrets_export(in, 3, "correct horse battery", 0, &rc);
    CHECK(en2 && strcmp(cJSON_GetObjectItem(en, "salt")->valuestring, cJSON_GetObjectItem(en2, "salt")->valuestring) &&
          strcmp(cJSON_GetObjectItem(en, "iv")->valuestring, cJSON_GetObjectItem(en2, "iv")->valuestring) &&
          strcmp(cJSON_GetObjectItem(en, "ct")->valuestring, cJSON_GetObjectItem(en2, "ct")->valuestring), "fresh salt / iv every time");
    cJSON_Delete(en2);
    free(txt);
    cJSON_Delete(en);

    /* nothing to export: still a valid (empty) envelope */
    cJSON *e0 = bk_secrets_export(NULL, 0, "correct horse battery", BK_ITER_MIN, &rc);
    CHECK(e0 && bk_secrets_import(e0, "correct horse battery", out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_OK && n == 0, "empty set round trip");
    cJSON_Delete(e0);

    /* custom iteration count is recorded and honoured */
    cJSON *e1 = bk_secrets_export(in, 1, "correct horse battery", BK_ITER_MIN, &rc);
    CHECK(e1 && cJSON_GetObjectItem(e1, "iter")->valuedouble == BK_ITER_MIN && bk_secrets_import(e1, "correct horse battery", out, 1, &n, err, sizeof(err)) == BK_OK, "iter 10000");
    cJSON_Delete(e1);

    /* export refusals */
    CHECK(bk_secrets_export(in, 3, "short", 0, &rc) == NULL && rc == BK_E_PASSPHRASE, "weak passphrase refused");
    CHECK(bk_secrets_export(in, 3, "correct horse battery", BK_ITER_MIN - 1, &rc) == NULL && rc == BK_E_ARG, "iter too low");
    CHECK(bk_secrets_export(in, 3, "correct horse battery", BK_ITER_MAX + 1, &rc) == NULL && rc == BK_E_ARG, "iter too high");
    CHECK(bk_secrets_export(NULL, 1, NULL, 0, &rc) == NULL && rc == BK_E_ARG, "null list");
    CHECK(bk_secrets_export(in, BK_MAX_SERVICES + 1, NULL, 0, NULL) == NULL, "too many");

    /* plaintext of an authentic message that is not {"services":{...}} is a format error, not a crash */
    {
        uint8_t salt[16] = { 1 }, iv[12] = { 2 }, key[32], ct[64], tag[16];
        const char *pw = "correct horse battery";
        CHECK(auth_pbkdf2_sha256((const uint8_t *)pw, strlen(pw), salt, 16, BK_ITER_MIN, key, 32) == 0, "pbkdf2");
        static const char *const docs[] = { "not json", "{\"services\":5}", "{\"x\":1}", "[1]" };
        for (size_t i = 0; i < 4; i++) {
            size_t l = strlen(docs[i]);
            bk_aes256gcm_seal(key, iv, (const uint8_t *)BK_AAD, strlen(BK_AAD), (const uint8_t *)docs[i], l, ct, tag);
            cJSON *e = cJSON_CreateObject();
            char s64[64], i64[64], c64[256], t64[64];
            bk_b64_encode(salt, 16, s64, sizeof(s64));
            bk_b64_encode(iv, 12, i64, sizeof(i64));
            bk_b64_encode(ct, l, c64, sizeof(c64));
            bk_b64_encode(tag, 16, t64, sizeof(t64));
            cJSON_AddBoolToObject(e, "encrypted", 1);
            cJSON_AddStringToObject(e, "alg", BK_ALG);
            cJSON_AddNumberToObject(e, "iter", BK_ITER_MIN);
            cJSON_AddStringToObject(e, "salt", s64);
            cJSON_AddStringToObject(e, "iv", i64);
            cJSON_AddStringToObject(e, "ct", c64);
            cJSON_AddStringToObject(e, "tag", t64);
            CHECK(bk_secrets_import(e, pw, out, BK_MAX_SERVICES, &n, err, sizeof(err)) == BK_E_FORMAT && n == 0, "authentic but wrong content #%zu", i);
            cJSON_Delete(e);
        }
    }
}

int main(void)
{
    test_b64();
    test_passphrase();
    test_services_json();
    test_aead_vectors();
    test_envelope();
    test_roundtrip();
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
