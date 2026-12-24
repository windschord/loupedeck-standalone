#include "nvs_keep.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "nvs_keep";

#define NVS_LABEL    "nvs"
#define KEEP_LABEL   "nvs_keep"
#define KEEP_TYPE    ((esp_partition_type_t)0x40)       /* our own, not "data" */
#define KEEP_SUBTYPE ((esp_partition_subtype_t)0)
#define SECTOR       4096
#define PAGE_ENTRIES 126

/* nvs_keep: the sectors of nvs as they were, then one sector with this mark. The mark is written last (and magic after the rest
 * of it) and removed first, so a mark means: the copy is complete, and nvs may be erased or half written. */
typedef struct {
    uint32_t size;
    uint32_t crc;       /* of the copy */
    uint32_t entries;   /* in it: the NVS library does not tell when it could not read some */
    uint32_t zero;
    char magic[8];
} mark_t;
static const char MAGIC[8] = { 'N', 'V', 'S', 'K', 'E', 'E', 'P', '1' };

static const esp_partition_t *s_nvs, *s_keep;       /* s_keep: NULL if it cannot be used */
static esp_partition_t s_view;                      /* the NVS library keeps a pointer to it */

/* ---- raw sectors */

static bool part_crc(const esp_partition_t *p, uint32_t size, uint32_t *crc)
{
    uint8_t b[256];
    *crc = 0;
    for (uint32_t at = 0; at < size; at += sizeof(b)) {
        if (esp_partition_read(p, at, b, sizeof(b)) != ESP_OK) {
            return false;
        }
        *crc = esp_rom_crc32_le(*crc, b, sizeof(b));
    }
    return true;
}

static bool raw_copy(const esp_partition_t *from, const esp_partition_t *to, uint32_t size, uint32_t *crc)
{
    if (!part_crc(from, size, crc) || esp_partition_erase_range(to, 0, size) != ESP_OK) {
        return false;
    }
    uint8_t b[256];
    for (uint32_t at = 0; at < size; at += sizeof(b)) {
        if (esp_partition_read(from, at, b, sizeof(b)) != ESP_OK || esp_partition_write(to, at, b, sizeof(b)) != ESP_OK) {
            return false;
        }
    }
    uint32_t written;
    return part_crc(to, size, &written) && written == *crc;
}

/* ---- the copy */

typedef enum { COPY_NONE, COPY_VALID, COPY_DAMAGED /* marked, but it is not what was written */, COPY_UNKNOWN /* cannot be read */ } copy_t;

static uint32_t s_entries;      /* of the copy, if it is valid */

static copy_t copy_state(void)
{
    mark_t m;
    uint32_t crc;
    if (esp_partition_read(s_keep, s_nvs->size, &m, sizeof(m)) != ESP_OK) {
        return COPY_UNKNOWN;
    }
    if (memcmp(m.magic, MAGIC, sizeof(MAGIC)) != 0) {
        return COPY_NONE;
    }
    if (!part_crc(s_keep, s_nvs->size, &crc)) {
        return COPY_UNKNOWN;
    }
    s_entries = m.entries;
    return m.size == s_nvs->size && m.crc == crc ? COPY_VALID : COPY_DAMAGED;
}

static bool copy_make(uint32_t entries)
{
    mark_t m = { .size = s_nvs->size, .entries = entries };
    return esp_partition_erase_range(s_keep, s_nvs->size, SECTOR) == ESP_OK && raw_copy(s_nvs, s_keep, s_nvs->size, &m.crc) &&
           esp_partition_write(s_keep, s_nvs->size, &m, offsetof(mark_t, magic)) == ESP_OK &&
           esp_partition_write(s_keep, s_nvs->size + offsetof(mark_t, magic), MAGIC, sizeof(MAGIC)) == ESP_OK && copy_state() == COPY_VALID;
}

/* The copy holds secrets, and it must never come back over newer entries: the mark goes first. */
static bool copy_drop(void)
{
    static const char none[sizeof(MAGIC)];      /* zeros can be written over anything, also if erasing fails */
    esp_partition_write(s_keep, s_nvs->size + offsetof(mark_t, magic), none, sizeof(none));
    esp_partition_erase_range(s_keep, s_nvs->size, SECTOR);
    if (copy_state() != COPY_NONE) {
        return false;
    }
    if (esp_partition_erase_range(s_keep, 0, s_nvs->size) != ESP_OK) {
        ESP_LOGW(TAG, "the copy could not be erased; tried again at the next boot");
    }
    return true;
}

/* false: there is something that can be read, so it can be erased */
static bool copy_blank(void)
{
    uint32_t b[64];
    for (uint32_t at = 0; at < s_nvs->size + SECTOR; at += sizeof(b)) {
        if (esp_partition_read(s_keep, at, b, sizeof(b)) != ESP_OK) {
            return true;        /* leave it alone */
        }
        for (size_t i = 0; i < sizeof(b) / sizeof(b[0]); i++) {
            if (b[i] != UINT32_MAX) {
                return false;
            }
        }
    }
    return true;
}

/* ---- entries */

/* The value of any type as bytes (to be freed), or NULL */
static void *entry_get(nvs_handle_t h, const nvs_entry_info_t *e, size_t *len)
{
    esp_err_t err = ESP_ERR_NVS_TYPE_MISMATCH;
    *len = e->type == NVS_TYPE_STR || e->type == NVS_TYPE_BLOB ? 0 : (size_t)(e->type & 0x0f);     /* U8 0x01 .. I64 0x18 */
    if (e->type == NVS_TYPE_STR) {
        err = nvs_get_str(h, e->key, NULL, len);
    } else if (e->type == NVS_TYPE_BLOB) {
        err = nvs_get_blob(h, e->key, NULL, len);
    } else {
        err = ESP_OK;
    }
    void *v = err == ESP_OK ? calloc(1, *len + 1) : NULL;
    if (!v) {
        return NULL;
    }
    switch (e->type) {
    case NVS_TYPE_U8:   err = nvs_get_u8(h, e->key, v);         break;
    case NVS_TYPE_I8:   err = nvs_get_i8(h, e->key, v);         break;
    case NVS_TYPE_U16:  err = nvs_get_u16(h, e->key, v);        break;
    case NVS_TYPE_I16:  err = nvs_get_i16(h, e->key, v);        break;
    case NVS_TYPE_U32:  err = nvs_get_u32(h, e->key, v);        break;
    case NVS_TYPE_I32:  err = nvs_get_i32(h, e->key, v);        break;
    case NVS_TYPE_U64:  err = nvs_get_u64(h, e->key, v);        break;
    case NVS_TYPE_I64:  err = nvs_get_i64(h, e->key, v);        break;
    case NVS_TYPE_STR:  err = nvs_get_str(h, e->key, v, len);   break;
    case NVS_TYPE_BLOB: err = nvs_get_blob(h, e->key, v, len);  break;
    default:            err = ESP_ERR_NVS_TYPE_MISMATCH;        break;
    }
    if (err != ESP_OK) {
        free(v);
        return NULL;
    }
    return v;
}

static esp_err_t entry_set(nvs_handle_t h, const nvs_entry_info_t *e, const void *v, size_t len)
{
    switch (e->type) {
    case NVS_TYPE_U8:   return nvs_set_u8(h, e->key, *(const uint8_t *)v);
    case NVS_TYPE_I8:   return nvs_set_i8(h, e->key, *(const int8_t *)v);
    case NVS_TYPE_U16:  return nvs_set_u16(h, e->key, *(const uint16_t *)v);
    case NVS_TYPE_I16:  return nvs_set_i16(h, e->key, *(const int16_t *)v);
    case NVS_TYPE_U32:  return nvs_set_u32(h, e->key, *(const uint32_t *)v);
    case NVS_TYPE_I32:  return nvs_set_i32(h, e->key, *(const int32_t *)v);
    case NVS_TYPE_U64:  return nvs_set_u64(h, e->key, *(const uint64_t *)v);
    case NVS_TYPE_I64:  return nvs_set_i64(h, e->key, *(const int64_t *)v);
    case NVS_TYPE_STR:  return nvs_set_str(h, e->key, v);
    case NVS_TYPE_BLOB: return nvs_set_blob(h, e->key, v, len);
    default:            return ESP_ERR_NVS_TYPE_MISMATCH;
    }
}

static void *entry_read(const char *part, const nvs_entry_info_t *e, size_t *len)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(part, e->namespace_name, NVS_READONLY, &h) != ESP_OK) {
        return NULL;
    }
    void *v = entry_get(h, e, len);
    nvs_close(h);
    return v;
}

static bool entry_write(const nvs_entry_info_t *e)
{
    size_t len;
    nvs_handle_t h;
    void *v = entry_read(KEEP_LABEL, e, &len);
    bool ok = false;
    if (v && nvs_open(e->namespace_name, NVS_READWRITE, &h) == ESP_OK) {
        ok = entry_set(h, e, v, len) == ESP_OK && nvs_commit(h) == ESP_OK;
        nvs_close(h);
    }
    free(v);
    return ok;
}

static bool entry_same(const nvs_entry_info_t *e)
{
    size_t len, len2;
    void *v = entry_read(KEEP_LABEL, e, &len), *w = entry_read(NVS_LABEL, e, &len2);
    const bool same = v && w && len == len2 && memcmp(v, w, len) == 0;
    free(v);
    free(w);
    return same;
}

static bool entry_there(const nvs_entry_info_t *e)
{
    size_t len;
    void *w = entry_read(NVS_LABEL, e, &len);
    free(w);
    return w != NULL;
}

static bool entry_add(const nvs_entry_info_t *e) { return entry_there(e) || entry_write(e); }

/* In nvs while the copy is there: what this repair wrote is the same in the copy (and what cannot be read is no value) */
static bool entry_not_newer(const nvs_entry_info_t *e) { return entry_same(e) || !entry_there(e); }

/* Does fn hold for every entry of this partition? n: how many there are */
static bool entries_all(const char *part, bool (*fn)(const nvs_entry_info_t *), uint32_t *n)
{
    *n = 0;
    nvs_iterator_t it = NULL;
    esp_err_t err = nvs_entry_find(part, NULL, NVS_TYPE_ANY, &it);
    bool ok = true;
    while (ok && err == ESP_OK) {
        nvs_entry_info_t e;
        ok = nvs_entry_info(it, &e) == ESP_OK && (!fn || fn(&e));
        ++*n;
        err = ok ? nvs_entry_next(&it) : ESP_FAIL;
    }
    nvs_release_iterator(it);
    return ok && err == ESP_ERR_NVS_NOT_FOUND;      /* the regular end */
}

static bool copy_all(bool (*fn)(const nvs_entry_info_t *))
{
    uint32_t n;
    return entries_all(KEEP_LABEL, fn, &n) && n == s_entries;
}

/* As at the next boot: what the library has in RAM may be better than what is in the flash */
static bool reopen(void)
{
    nvs_flash_deinit();
    return nvs_flash_init() == ESP_OK;
}

/* ---- */

/* The sectors of nvs in p, not to be written, under the given name. NVS can be read without a free page. */
static esp_err_t open_view(const esp_partition_t *p, const char *label)
{
    s_view = *p;
    s_view.size = s_nvs->size;
    s_view.readonly = true;
    strcpy(s_view.label, label);
    return nvs_flash_init_partition_ptr(&s_view);
}

static esp_err_t open_read_only(const esp_partition_t *p, nvs_keep_result_t *result)
{
    *result = NVS_KEEP_READ_ONLY;
    ESP_LOGE(TAG, "NVS could not be repaired and is only read: nothing was erased, but changes of the password, API tokens and "
                  "service links are gone after a restart");
    return open_view(p, NVS_LABEL);
}

/* There is a valid copy: write its entries into an empty nvs. If the repair was interrupted and another firmware, which does not
 * know the copy, has used nvs since, its entries are newer: only what is missing is added then. */
static esp_err_t repair(bool resumed, nvs_keep_result_t *result)
{
    bool newer = resumed;       /* until it is known */
    if (open_view(s_keep, KEEP_LABEL) == ESP_OK) {
        if (resumed) {
            const esp_err_t err = nvs_flash_init();
            if (err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
                nvs_flash_deinit_partition(KEEP_LABEL);
                return err;
            }
            uint32_t n;
            newer = err == ESP_OK ? !entries_all(NVS_LABEL, entry_not_newer, &n) : err != ESP_ERR_NVS_NO_FREE_PAGES;
        }
        bool ok = copy_all(NULL);
        if (newer) {
            ok = ok && copy_all(entry_add) && reopen() && copy_all(entry_there);
        } else if (ok) {
            nvs_flash_deinit();
            ok = esp_partition_erase_range(s_nvs, 0, s_nvs->size) == ESP_OK && nvs_flash_init() == ESP_OK &&
                 copy_all(entry_write) && reopen() && copy_all(entry_same);
        }
        nvs_flash_deinit_partition(KEEP_LABEL);
        if (ok && copy_drop()) {
            ESP_LOGW(TAG, "NVS had no free page: repaired, all entries are back");
            *result = NVS_KEEP_REPAIRED;
            return ESP_OK;
        }
        nvs_flash_deinit();
    }
    uint32_t crc;
    if (!newer && raw_copy(s_keep, s_nvs, s_nvs->size, &crc) && copy_drop()) {
        return open_read_only(s_nvs, result);
    }
    return open_read_only(s_keep, result);      /* the copy stays, and the next boot goes on here */
}

/* Can the entries fit when one page stays free? If not, do not wear the flash at every boot. */
static bool can_fit(uint32_t *entries)
{
    nvs_stats_t st = { 0 };
    bool ok = open_view(s_nvs, NVS_LABEL) == ESP_OK && nvs_get_stats(NVS_LABEL, &st) == ESP_OK && entries_all(NVS_LABEL, NULL, entries);
    nvs_flash_deinit();
    return ok && st.used_entries <= (s_nvs->size / SECTOR - 1) * PAGE_ENTRIES;
}

esp_err_t nvs_keep_init(nvs_keep_result_t *result)
{
    *result = NVS_KEEP_AS_IS;
    s_nvs = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, NVS_LABEL);
    if (!s_nvs) {
        return nvs_flash_init();
    }
    s_keep = esp_partition_find_first(KEEP_TYPE, KEEP_SUBTYPE, KEEP_LABEL);
    if (s_keep && s_keep->size < s_nvs->size + SECTOR) {
        s_keep = NULL;
    }
    if (s_keep) {
        copy_t state = copy_state();
        for (int i = 0; i < 3 && state == COPY_UNKNOWN; i++) {
            state = copy_state();
        }
        switch (state) {
        case COPY_VALID:
            ESP_LOGW(TAG, "a repair of NVS was interrupted: going on");
            return repair(true, result);
        case COPY_UNKNOWN:      /* nvs may be half written: change nothing, the next boot looks again */
            return open_read_only(s_nvs, result);
        case COPY_DAMAGED:
            ESP_LOGE(TAG, "the copy in nvs_keep is damaged: not used, and left as it is");
            break;
        case COPY_NONE:
            if (!copy_blank()) {
                esp_partition_erase_range(s_keep, 0, s_nvs->size + SECTOR);     /* no secrets stay behind */
            }
            break;
        }
    }
    esp_err_t err = nvs_flash_init();
    if (err != ESP_ERR_NVS_NO_FREE_PAGES) {
        return err;
    }
    uint32_t entries;
    if (s_keep && can_fit(&entries) && copy_make(entries)) {
        return repair(false, result);
    }
    return open_read_only(s_nvs, result);
}
