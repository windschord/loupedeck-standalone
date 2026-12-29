/* Saving that is all or nothing, also when the flash fails and also after a restart (REQ-0037, REQ-0055).
 *
 * The NVS library alone does not give that. When a write or an erase fails while a value is replaced, the call fails, but at the
 * next start the new value can be there all the same (ESP_ERR_NVS_REMOVE_FAILED), and of a blob neither the old nor the new one.
 *
 * So the old values are written first, all in one entry ("undo", a string: one entry is there or it is not). Then the new
 * values are written, and removing "undo" is what makes them count. While it is there, the old values are the ones that count:
 * they are put back at once, else at the next save, else at the next start, and until then nvs_keep_get() returns them.
 *
 * Two cases are left:
 * - Removing "undo" fails half-way, then nothing in NVS can be read to see whether it still counts, and it stays so until the
 *   restart. The save is refused, but the new values may be there after it. Never only some of them.
 * - Erasing a page, whose entries were moved to another one before, stops half-way and leaves its header as it was, but not its
 *   entries. The library then takes the damaged page and drops the other one: what was moved is lost, also without a save. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "nvs_keep_priv.h"

static const char *TAG = "nvs_save";

#define UNDO_NS   "nvs_keep"
#define UNDO_KEY  "undo"
#define UNDO_MAX  4000      /* the longest string of the library, with the 0 at its end */
#define HEAD_MAX  64        /* more than the line before a value */
#define NONE      (-1)      /* length of a value that is not there */

static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_lock;
static char *s_undo;        /* the entry, as long as it is or may be in NVS */
static volatile bool s_unsettled;   /* settle() did not succeed yet, or NVS cannot be written: the next save tries again first */
static bool s_refused;      /* the caller was told that a save failed, and it is not known what is in NVS: s_undo counts */

/* Secrets do not stay in the heap */
static void drop(char **text)
{
    if (*text) {
        memset(*text, 0, strlen(*text));
        free(*text);
        *text = NULL;
    }
}

/* ---- one value, as bytes (a u8 as its digits) */

static esp_err_t not_failed(esp_err_t err)
{
    return err == ESP_OK && nvs_keep_failed() ? ESP_FAIL : err;
}

/* *value is to be freed; *len: NONE if it is not there */
static esp_err_t value_read(const char *ns, const char *key, char kind, char **value, int *len)
{
    *value = NULL;
    *len = NONE;
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return not_failed(err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err);
    }
    uint8_t u8 = 0;
    size_t n = 0;
    err = kind == NVS_KEEP_U8 ? nvs_get_u8(h, key, &u8) : kind == NVS_KEEP_STR ? nvs_get_str(h, key, NULL, &n) : nvs_get_blob(h, key, NULL, &n);
    if (err == ESP_OK) {
        char *v = calloc(1, (kind == NVS_KEEP_U8 ? 4 : n) + 1);
        if (!v) {
            err = ESP_ERR_NO_MEM;
        } else if (kind == NVS_KEEP_U8) {
            n = (size_t)snprintf(v, 4, "%u", u8);
        } else {
            err = kind == NVS_KEEP_STR ? nvs_get_str(h, key, v, &n) : nvs_get_blob(h, key, v, &n);
            n -= kind == NVS_KEEP_STR && err == ESP_OK ? 1 : 0;
        }
        if (err == ESP_OK) {
            *value = v;
            *len = (int)n;
        } else {
            drop(&v);
        }
    }
    nvs_close(h);
    err = not_failed(err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err);
    if (err != ESP_OK) {
        drop(value);
        *len = NONE;
    }
    return err;
}

static esp_err_t value_write(const char *ns, const char *key, char kind, const char *value, int len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    if (len == NONE) {
        err = nvs_erase_key(h, key);
        err = err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
    } else if (kind == NVS_KEEP_U8) {
        err = nvs_set_u8(h, key, (uint8_t)atoi(value));
    } else {
        err = kind == NVS_KEEP_STR ? nvs_set_str(h, key, value) : nvs_set_blob(h, key, value, (size_t)len);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return not_failed(err);
}

static uint32_t value_crc(const char *value, int len)
{
    return len == NONE ? 0 : esp_rom_crc32_le(1, (const uint8_t *)value, (uint32_t)len);
}

/* ---- the entry: for every value a line "namespace key kind crc-of-the-new-value length", then the old value and a line end */

typedef struct {
    char ns[16], key[16], kind;
    unsigned long new_crc;
    int len;            /* of the old value, or NONE */
    const char *old;
} undo_t;

/* The next one at *at; false: the end, or not understood */
static bool undo_next(const char **at, undo_t *u)
{
    int n = 0;
    if (sscanf(*at, "%15s %15s %c %lx %d%n", u->ns, u->key, &u->kind, &u->new_crc, &u->len, &n) != 5 || (*at)[n] != '\n' || u->len < NONE) {
        return false;
    }
    u->old = *at + n + 1;
    const size_t len = u->len > 0 ? (size_t)u->len : 0;
    if (strnlen(u->old, len + 1) != len + 1 || u->old[len] != '\n') {
        return false;
    }
    *at = u->old + len + 1;
    return true;
}

/* Does the old value count, not what is in NVS now? Not if something else wrote it since then, like another firmware. If that one
 * removed it, it does come back: a replacement that failed can leave nothing, too. */
static bool undo_counts(const undo_t *u, const char *now, int len)
{
    return len == NONE || value_crc(now, len) == u->new_crc;
}

static esp_err_t undo_read(char **text)
{
    int len;
    return value_read(UNDO_NS, UNDO_KEY, NVS_KEEP_STR, text, &len);
}

/* Puts the old values back. False: not (completely) possible now, s_undo stays. */
static bool roll_back(void)
{
    const char *at = s_undo;
    undo_t u;
    while (undo_next(&at, &u)) {
        char *now, *old = NULL;
        int len;
        if (value_read(u.ns, u.key, u.kind, &now, &len) != ESP_OK) {
            return false;
        }
        const bool put = undo_counts(&u, now, len) && (len != NONE || u.len != NONE);
        drop(&now);
        if (put && u.len != NONE && !(old = calloc(1, (size_t)u.len + 1))) {
            return false;
        }
        if (old) {
            memcpy(old, u.old, (size_t)u.len);
        }
        const bool ok = !put || value_write(u.ns, u.key, u.kind, old, u.len) == ESP_OK;
        drop(&old);
        if (!ok) {
            return false;
        }
    }
    if (value_write(UNDO_NS, UNDO_KEY, NVS_KEEP_STR, NULL, NONE) != ESP_OK) {
        return false;
    }
    ESP_LOGW(TAG, "a save that failed or was interrupted: the values from before it are back");
    drop(&s_undo);
    return true;
}

/* After an error the library must be opened again: only then it shows what is really in the flash, and can write again.
 * False: the state is not known, s_undo stays. */
static bool look_again(void)
{
    nvs_keep_result_t r;
    char *text;
    for (int i = 0; i < 3; i++) {
        if (nvs_keep_open(&r) == ESP_OK && undo_read(&text) == ESP_OK) {
            if (text || !s_refused) {
                drop(&s_undo);
                s_undo = text;
            }
            return true;
        }
    }
    return false;
}

typedef enum { UNSETTLED, OLD_VALUES, NO_UNDO /* nothing had to be put back: whatever is in NVS counts */ } settled_t;

/* Until nothing of a failed save is left, neither in NVS nor in s_undo. UNSETTLED: tried again before the next save. */
static settled_t settle(void)
{
    s_unsettled = true;
    bool pending = false;
    for (int i = 0; i < 3; i++) {
        if (!look_again()) {
            continue;
        }
        pending = pending || s_undo;    /* removing "undo" at the end of roll_back() can fail, and it is gone all the same */
        const bool can_write = !nvs_keep_is_view();
        /* "undo" may be gone from NVS although the save was refused: then it must be there again before anything is put back */
        if (!s_undo || (can_write && value_write(UNDO_NS, UNDO_KEY, NVS_KEEP_STR, s_undo, 0) == ESP_OK && roll_back())) {
            s_unsettled = !can_write;
            s_refused = false;
            return pending ? OLD_VALUES : NO_UNDO;
        }
    }
    ESP_LOGE(TAG, "NVS cannot be written: the values from before the last save count, and are put back as soon as it can be");
    s_refused = s_undo;     /* it stays, whatever is found now */
    look_again();       /* after the failed attempt nothing could be read, also not what has nothing to do with the save */
    s_unsettled = true;
    return UNSETTLED;
}

/* ---- */

esp_err_t nvs_keep_init(nvs_keep_result_t *result)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    }
    const esp_err_t err = nvs_keep_open(result);
    if (err != ESP_OK) {
        return err;
    }
    const esp_err_t read = undo_read(&s_undo);
    if (read != ESP_OK && !look_again()) {
        return read;        /* it is not known which values count: the device restarts and looks again */
    }
    if (s_undo && !nvs_keep_is_view() && !roll_back()) {
        settle();
    }
    if (nvs_keep_read_only()) {
        *result = NVS_KEEP_READ_ONLY;
    }
    return ESP_OK;
}

bool nvs_keep_read_only(void)
{
    return s_unsettled || nvs_keep_is_view();
}

esp_err_t nvs_keep_get(const char *ns, const char *key, nvs_keep_kind_t kind, void *out, size_t *len)
{
    char *now, u8[4];
    int n;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (nvs_keep_failed()) {
        settle();
    }
    esp_err_t err = value_read(ns, key, (char)kind, &now, &n);
    const char *v = now, *at = s_undo;
    undo_t u;
    while (at && undo_next(&at, &u)) {
        if (strcmp(u.ns, ns) == 0 && strcmp(u.key, key) == 0 && (err != ESP_OK || undo_counts(&u, now, n))) {
            v = u.old;
            n = u.len;
            err = ESP_OK;
        }
    }
    if (err == ESP_OK && n == NONE) {
        err = ESP_ERR_NVS_NOT_FOUND;
    } else if (err == ESP_OK && kind == NVS_KEEP_U8) {
        snprintf(u8, sizeof(u8), "%.*s", n, v);
        *(uint8_t *)out = (uint8_t)atoi(u8);
    } else if (err == ESP_OK) {
        const size_t need = (size_t)n + (kind == NVS_KEEP_STR ? 1 : 0);
        if (need > *len) {
            err = ESP_ERR_NVS_INVALID_LENGTH;
        } else {
            memcpy(out, v, (size_t)n);
            if (kind == NVS_KEEP_STR) {
                ((char *)out)[n] = 0;
            }
        }
        *len = need;
    }
    drop(&now);
    xSemaphoreGive(s_lock);
    return err;
}

/* The new value as bytes; NULL and NONE: remove it. digits: room for a u8 */
static const char *item_value(const nvs_keep_item_t *it, char digits[4], int *len)
{
    const char *v = it->value;
    if (!v) {
        *len = NONE;
    } else if (it->kind == NVS_KEEP_U8) {
        *len = snprintf(digits, 4, "%u", *(const uint8_t *)v);
        v = digits;
    } else {
        *len = it->kind == NVS_KEEP_BLOB ? (int)it->len : (int)strlen(v);
    }
    return v;
}

/* The old values of the items as text for "undo". *same: they are the new ones already. */
static esp_err_t undo_make(const nvs_keep_item_t *item, int n, char **text, bool *same)
{
    esp_err_t err = ESP_OK;
    size_t at = 0;
    *same = true;
    char *t = calloc(1, UNDO_MAX);
    if (!t) {
        return ESP_ERR_NO_MEM;
    }
    for (int i = 0; i < n && err == ESP_OK; i++) {
        char *old, digits[4];
        int len;
        err = value_read(item[i].ns, item[i].key, (char)item[i].kind, &old, &len);
        if (err != ESP_OK) {
            break;
        }
        int vlen;
        const char *v = item_value(&item[i], digits, &vlen);
        *same = *same && len == vlen && (len == NONE || memcmp(old, v, (size_t)len) == 0);
        if (len != NONE && (strlen(old) != (size_t)len || (size_t)len + HEAD_MAX >= UNDO_MAX)) {
            drop(&old);     /* not from nvs_keep_save(), so a damaged one: replacing it must be possible, and it is not worth keeping */
            continue;
        }
        const int w = snprintf(t + at, UNDO_MAX - at, "%s %s %c %lx %d\n%s\n", item[i].ns, item[i].key, (char)item[i].kind,
                               (unsigned long)value_crc(v, vlen), len, len == NONE ? "" : old);
        if (w < 0 || (size_t)w >= UNDO_MAX - at) {      /* all are good, but saved one by one they were not too much */
            err = ESP_ERR_INVALID_SIZE;
        } else {
            at += (size_t)w;
        }
        drop(&old);
    }
    if (err != ESP_OK) {
        memset(t, 0, UNDO_MAX);
        free(t);
        return err;
    }
    *text = t;
    return ESP_OK;
}

static esp_err_t save(const nvs_keep_item_t *item, int n)
{
    bool same;
    char *text;
    if ((s_unsettled || nvs_keep_failed()) && settle() == UNSETTLED) {
        return ESP_FAIL;
    }
    if (nvs_keep_is_view()) {
        return ESP_ERR_NVS_READ_ONLY;
    }
    size_t sum = 0;     /* it must be possible to keep them when they are the old ones */
    for (int i = 0; i < n; i++) {
        char digits[4];
        int len;
        const char *v = item_value(&item[i], digits, &len);
        if (v && memchr(v, 0, (size_t)len)) {
            return ESP_ERR_INVALID_ARG;
        }
        sum += (v ? (size_t)len : 0) + HEAD_MAX;
    }
    if (sum >= UNDO_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t err = undo_make(item, n, &text, &same);
    if (err != ESP_OK) {
        return err;
    }
    if (same) {
        drop(&text);
        return ESP_OK;
    }
    s_undo = text;
    err = value_write(UNDO_NS, UNDO_KEY, NVS_KEEP_STR, text, (int)strlen(text));
    for (int i = 0; i < n && err == ESP_OK; i++) {
        char digits[4];
        int len;
        const char *v = item_value(&item[i], digits, &len);
        err = value_write(item[i].ns, item[i].key, (char)item[i].kind, v, len);
    }
    const bool written = err == ESP_OK;
    if (written) {
        err = value_write(UNDO_NS, UNDO_KEY, NVS_KEEP_STR, NULL, NONE);
        if (err == ESP_OK) {
            drop(&s_undo);
            return ESP_OK;
        }
    }
    const settled_t now = settle();
    if (written && now == NO_UNDO) {    /* it is gone, whatever the library said */
        return ESP_OK;
    }
    ESP_LOGE(TAG, "not saved: %s", esp_err_to_name(err));
    return err;
}

esp_err_t nvs_keep_save(const nvs_keep_item_t *item, int n)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const esp_err_t err = save(item, n);
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t nvs_keep_put(const nvs_keep_item_t *item, uint32_t wait_ms)
{
    char digits[4];
    int len;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (s_unsettled || nvs_keep_failed()) {     /* putting old values back is left to the next save: it takes time and stack */
        s_unsettled = !look_again() || s_undo || nvs_keep_is_view();
    }
    const char *v = item_value(item, digits, &len);
    const esp_err_t err = value_write(item->ns, item->key, (char)item->kind, v, len);
    xSemaphoreGive(s_lock);
    return err;
}
