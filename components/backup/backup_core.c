/* Pure parts of the settings backup (docs/BACKUP.md): see include/backup.h. No ESP-IDF headers; host tested. */
#include "backup.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "auth_crypto.h"

#define ERR(...) do { if (err && err_len) { snprintf(err, err_len, __VA_ARGS__); } } while (0)

void bk_wipe(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) {
        *v++ = 0;
    }
}

int bk_passphrase_check(const char *pass, char *err, size_t err_len)
{
    size_t n = pass ? strlen(pass) : 0;
    if (n < BK_PASS_MIN || n > BK_PASS_MAX) {
        ERR("パスフレーズは %d〜%d バイト (半角 %d〜%d 文字) にしてください", BK_PASS_MIN, BK_PASS_MAX, BK_PASS_MIN, BK_PASS_MAX);
        return BK_E_PASSPHRASE;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)pass[i];
        if (c < 0x20 || c == 0x7f) {
            ERR("パスフレーズに制御文字は使えません");
            return BK_E_PASSPHRASE;
        }
    }
    return BK_OK;
}

/* ---------------------------------------------------------------- base64 */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t bk_b64_encoded_len(size_t n)
{
    return (n + 2) / 3 * 4;
}

int bk_b64_encode(const uint8_t *in, size_t n, char *out, size_t cap)
{
    size_t need = bk_b64_encoded_len(n);
    if (!out || (n && !in) || cap < need + 1 || need > 0x7fffffffu) {
        return -1;
    }
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < n) {
            v |= (uint32_t)in[i + 1] << 8;
        }
        if (i + 2 < n) {
            v |= in[i + 2];
        }
        out[o++] = B64[(v >> 18) & 63];
        out[o++] = B64[(v >> 12) & 63];
        out[o++] = i + 1 < n ? B64[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < n ? B64[v & 63] : '=';
    }
    out[o] = 0;
    return (int)o;
}

static int b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

int bk_b64_decode(const char *in, size_t n, uint8_t *out, size_t cap)
{
    if (!in || n % 4 != 0 || (n && !out)) {
        return -1;
    }
    size_t o = 0;
    for (size_t i = 0; i < n; i += 4) {
        int a = b64_val(in[i]), b = b64_val(in[i + 1]);
        bool last = i + 4 == n;
        bool p2 = last && in[i + 2] == '=', p3 = last && in[i + 3] == '=';
        int c = p2 ? 0 : b64_val(in[i + 2]);
        int d = p3 || p2 ? 0 : b64_val(in[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0 || (p2 && !p3)) {
            return -1;
        }
        /* canonical: the unused low bits of the last quantum are zero */
        if ((p2 && (b & 15)) || (p3 && !p2 && (c & 3))) {
            return -1;
        }
        size_t k = p2 ? 1 : p3 ? 2 : 3;
        if (o + k > cap) {
            return -1;
        }
        uint32_t v = ((uint32_t)a << 18) | ((uint32_t)b << 12) | ((uint32_t)c << 6) | (uint32_t)d;
        out[o++] = (uint8_t)(v >> 16);
        if (k > 1) {
            out[o++] = (uint8_t)(v >> 8);
        }
        if (k > 2) {
            out[o++] = (uint8_t)v;
        }
    }
    return (int)o;
}

/* ---------------------------------------------------------------- credentials <-> JSON */

cJSON *bk_services_to_json(const bk_secret_t *v, size_t n)
{
    cJSON *o = cJSON_CreateObject();
    for (size_t i = 0; o && i < n; i++) {
        cJSON *e = cJSON_AddObjectToObject(o, v[i].service);
        if (!e || !cJSON_AddStringToObject(e, "client_id", v[i].sec.client_id) ||
            !cJSON_AddStringToObject(e, "refresh_token", v[i].sec.refresh_token)) {
            cJSON_Delete(o);
            return NULL;
        }
    }
    return o;
}

static bool service_id_ok(const char *id)
{
    size_t n = id ? strlen(id) : 0;
    if (n == 0 || n > SVC_SERVICE_ID_MAX) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

int bk_services_from_json(const cJSON *services, bk_secret_t *out, size_t max, size_t *n, char *err, size_t err_len)
{
    if (n) {
        *n = 0;
    }
    if (!out || !n || !cJSON_IsObject(services)) {
        ERR("連携情報の形式が不正です");
        return BK_E_FORMAT;
    }
    size_t cnt = 0;
    for (const cJSON *e = services->child; e; e = e->next) {
        if (cnt >= max || cnt >= BK_MAX_SERVICES) {
            ERR("連携情報のサービスが多すぎます");
            return BK_E_FORMAT;
        }
        const cJSON *cid = cJSON_GetObjectItemCaseSensitive(e, "client_id");
        const cJSON *rt = cJSON_GetObjectItemCaseSensitive(e, "refresh_token");
        if (!service_id_ok(e->string) || !cJSON_IsObject(e) || !cJSON_IsString(cid) || (rt && !cJSON_IsString(rt))) {
            ERR("連携情報の形式が不正です");
            return BK_E_FORMAT;
        }
        for (size_t i = 0; i < cnt; i++) {
            if (!strcmp(out[i].service, e->string)) {
                ERR("連携情報のサービスが重複しています");
                return BK_E_FORMAT;
            }
        }
        const char *r = rt ? rt->valuestring : "";
        if (strlen(cid->valuestring) > SVC_CLIENT_ID_MAX || strlen(r) > SVC_REFRESH_MAX) {
            ERR("%s: 認証情報が長すぎます", e->string);
            return BK_E_FORMAT;
        }
        bk_secret_t *d = &out[cnt];
        memset(d, 0, sizeof(*d));
        strcpy(d->service, e->string);
        strcpy(d->sec.client_id, cid->valuestring);
        strcpy(d->sec.refresh_token, r);
        char why[96] = "";
        if (!svc_secrets_check(&d->sec, why, sizeof(why))) {
            ERR("%s: %s", e->string, why);
            bk_wipe(d, sizeof(*d));
            return BK_E_FORMAT;
        }
        cnt++;
    }
    *n = cnt;
    return BK_OK;
}

/* ---------------------------------------------------------------- envelope */

static int add_b64(cJSON *o, const char *key, const uint8_t *b, size_t n)
{
    size_t cap = bk_b64_encoded_len(n) + 1;
    char *t = malloc(cap);
    if (!t) {
        return BK_E_NOMEM;
    }
    int rc = bk_b64_encode(b, n, t, cap) < 0 ? BK_E_ARG : cJSON_AddStringToObject(o, key, t) ? BK_OK : BK_E_NOMEM;
    free(t);
    return rc;
}

cJSON *bk_secrets_export(const bk_secret_t *v, size_t n, const char *pass, uint32_t iter, int *rc_out)
{
    int dummy;
    int *rc = rc_out ? rc_out : &dummy;
    *rc = BK_E_ARG;
    if ((n && !v) || n > BK_MAX_SERVICES) {
        return NULL;
    }
    if (pass && (*rc = bk_passphrase_check(pass, NULL, 0)) != BK_OK) {
        return NULL;
    }
    *rc = BK_E_NOMEM;
    cJSON *svc = bk_services_to_json(v, n);
    cJSON *env = cJSON_CreateObject();
    if (!svc || !env) {
        cJSON_Delete(svc);
        cJSON_Delete(env);
        return NULL;
    }
    if (!pass) {
        if (!cJSON_AddBoolToObject(env, "encrypted", false)) {
            cJSON_Delete(svc);
            cJSON_Delete(env);
            return NULL;
        }
        if (!cJSON_AddItemToObject(env, "services", svc)) {
            cJSON_Delete(svc);
            cJSON_Delete(env);
            return NULL;
        }
        *rc = BK_OK;
        return env;
    }
    /* {"services":{...}} is the plaintext that gets encrypted */
    cJSON *plain_obj = cJSON_CreateObject();
    char *plain = NULL;
    if (plain_obj) {
        if (cJSON_AddItemToObject(plain_obj, "services", svc)) {
            plain = cJSON_PrintUnformatted(plain_obj);
            svc = NULL;   /* owned by plain_obj now */
        }
    }
    cJSON_Delete(svc);         /* only when it was not moved */
    cJSON_Delete(plain_obj);   /* frees the moved svc as well */
    uint8_t *ct = NULL;
    uint8_t salt[BK_SALT_LEN], iv[BK_IV_LEN], tag[BK_TAG_LEN], key[BK_KEY_LEN];
    size_t pl = plain ? strlen(plain) : 0;
    int r = BK_E_NOMEM;
    if (!plain) {
        goto out;
    }
    ct = malloc(pl ? pl : 1);
    if (!ct) {
        goto out;
    }
    iter = iter ? iter : BK_ITER_DEFAULT;
    if (iter < BK_ITER_MIN || iter > BK_ITER_MAX) {
        r = BK_E_ARG;
        goto out;
    }
    r = BK_E_CRYPTO;
    if (auth_random(salt, sizeof(salt)) != 0 || auth_random(iv, sizeof(iv)) != 0 ||
        auth_pbkdf2_sha256((const uint8_t *)pass, strlen(pass), salt, sizeof(salt), iter, key, sizeof(key)) != 0) {
        goto out;
    }
    if (bk_aes256gcm_seal(key, iv, (const uint8_t *)BK_AAD, strlen(BK_AAD), (const uint8_t *)plain, pl, ct, tag) != 0) {
        goto out;
    }
    if (!cJSON_AddBoolToObject(env, "encrypted", true) || !cJSON_AddStringToObject(env, "alg", BK_ALG) ||
        !cJSON_AddNumberToObject(env, "iter", (double)iter)) {
        r = BK_E_NOMEM;
        goto out;
    }
    r = add_b64(env, "salt", salt, sizeof(salt));
    if (r == BK_OK) {
        r = add_b64(env, "iv", iv, sizeof(iv));
    }
    if (r == BK_OK) {
        r = add_b64(env, "ct", ct, pl);
    }
    if (r == BK_OK) {
        r = add_b64(env, "tag", tag, sizeof(tag));
    }
out:
    bk_wipe(key, sizeof(key));
    if (plain) {
        bk_wipe(plain, pl);
        free(plain);
    }
    free(ct);
    *rc = r;
    if (r != BK_OK) {
        cJSON_Delete(env);
        return NULL;
    }
    return env;
}

static int b64_field(const cJSON *env, const char *key, uint8_t *out, size_t cap, size_t *len)
{
    const cJSON *f = cJSON_GetObjectItemCaseSensitive(env, key);
    if (!cJSON_IsString(f)) {
        return -1;
    }
    int n = bk_b64_decode(f->valuestring, strlen(f->valuestring), out, cap);
    if (n < 0) {
        return -1;
    }
    *len = (size_t)n;
    return 0;
}

int bk_secrets_import(const cJSON *env, const char *pass, bk_secret_t *out, size_t max, size_t *n, char *err, size_t err_len)
{
    if (n) {
        *n = 0;
    }
    const cJSON *enc = cJSON_IsObject(env) ? cJSON_GetObjectItemCaseSensitive(env, "encrypted") : NULL;
    if (!out || !n || !cJSON_IsBool(enc)) {
        ERR("連携情報の形式が不正です");
        return BK_E_FORMAT;
    }
    if (!cJSON_IsTrue(enc)) {
        return bk_services_from_json(cJSON_GetObjectItemCaseSensitive(env, "services"), out, max, n, err, err_len);
    }
    const cJSON *alg = cJSON_GetObjectItemCaseSensitive(env, "alg");
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(env, "iter");
    if (!cJSON_IsString(alg) || strcmp(alg->valuestring, BK_ALG) != 0) {
        ERR("対応していない暗号方式です");
        return BK_E_FORMAT;
    }
    if (!cJSON_IsNumber(it) || it->valuedouble != (double)(uint32_t)it->valuedouble || it->valuedouble < BK_ITER_MIN ||
        it->valuedouble > BK_ITER_MAX) {
        ERR("暗号化パラメータ (iter) が範囲外です");
        return BK_E_FORMAT;
    }
    uint8_t salt[BK_SALT_LEN], iv[BK_IV_LEN], tag[BK_TAG_LEN], key[BK_KEY_LEN];
    size_t sl = 0, il = 0, tl = 0, cl = 0;
    uint8_t *ct = malloc(BK_CT_MAX);
    uint8_t *pt = malloc(BK_CT_MAX + 1);
    int rc = BK_E_NOMEM;
    cJSON *doc = NULL;
    if (!ct || !pt) {
        ERR("メモリが足りません");
        goto out;
    }
    rc = BK_E_FORMAT;
    if (b64_field(env, "salt", salt, sizeof(salt), &sl) || sl != sizeof(salt) || b64_field(env, "iv", iv, sizeof(iv), &il) ||
        il != sizeof(iv) || b64_field(env, "tag", tag, sizeof(tag), &tl) || tl != sizeof(tag) ||
        b64_field(env, "ct", ct, BK_CT_MAX, &cl) || cl == 0) {
        ERR("暗号化された連携情報が壊れています");
        goto out;
    }
    if (!pass || !pass[0]) {
        ERR("パスフレーズが必要です");
        rc = BK_E_PASSPHRASE;
        goto out;
    }
    rc = BK_E_CRYPTO;
    if (auth_pbkdf2_sha256((const uint8_t *)pass, strlen(pass), salt, sizeof(salt), (uint32_t)it->valuedouble, key, sizeof(key)) != 0) {
        ERR("鍵の計算に失敗しました");
        goto out;
    }
    int o = bk_aes256gcm_open(key, iv, (const uint8_t *)BK_AAD, strlen(BK_AAD), ct, cl, tag, pt);
    if (o != 0) {
        rc = o == BK_E_AUTH ? BK_E_AUTH : BK_E_CRYPTO;
        ERR(o == BK_E_AUTH ? "パスフレーズが違うか、連携情報が改変されています" : "復号に失敗しました");
        goto out;
    }
    pt[cl] = 0;
    doc = cJSON_Parse((const char *)pt);
    if (!doc) {
        ERR("連携情報の形式が不正です");
        rc = BK_E_FORMAT;
        goto out;
    }
    rc = bk_services_from_json(cJSON_GetObjectItemCaseSensitive(doc, "services"), out, max, n, err, err_len);
out:
    cJSON_Delete(doc);   /* holds the plaintext tokens */
    bk_wipe(key, sizeof(key));
    if (pt) {
        bk_wipe(pt, BK_CT_MAX + 1);
    }
    if (ct) {
        bk_wipe(ct, BK_CT_MAX);
    }
    free(pt);
    free(ct);
    return rc;
}
