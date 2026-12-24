#include "nvs_keep.h"
#include <stdbool.h>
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
#define KEEP_SUBTYPE ((esp_partition_subtype_t)0x40)
#define SECTOR       4096
#define PAGE_ENTRIES 126

/* nvs_keep: the sectors of nvs as they were, then one sector with this mark. The mark is written last and removed first, so a
 * valid mark means: the copy is complete, and nvs may be erased or half written. */
typedef struct {
    char magic[8];
    uint32_t size;
    uint32_t crc;       /* of the copy */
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

static bool copy_valid(void)
{
    mark_t m;
    uint32_t crc;
    return esp_partition_read(s_keep, s_nvs->size, &m, sizeof(m)) == ESP_OK && memcmp(m.magic, MAGIC, sizeof(MAGIC)) == 0 &&
           m.size == s_nvs->size && part_crc(s_keep, m.size, &crc) && crc == m.crc;
}

static bool copy_make(void)
{
    mark_t m = { .size = s_nvs->size };
    memcpy(m.magic, MAGIC, sizeof(MAGIC));
    return esp_partition_erase_range(s_keep, s_nvs->size, SECTOR) == ESP_OK && raw_copy(s_nvs, s_keep, s_nvs->size, &m.crc) &&
           esp_partition_write(s_keep, s_nvs->size, &m, sizeof(m)) == ESP_OK && copy_valid();
}

/* The copy holds secrets, and it must never come back over newer entries: the mark goes first. */
static bool copy_drop(void)
{
    static const mark_t none;       /* zeros can be written over anything, also if erasing fails */
    esp_partition_write(s_keep, s_nvs->size, &none, sizeof(none));
    esp_partition_erase_range(s_keep, s_nvs->size, SECTOR);
    if (copy_valid()) {
        return false;
    }
    if (esp_partition_erase_range(s_keep, 0, s_nvs->size) != ESP_OK) {
        ESP_LOGW(TAG, "the copy could not be erased; tried again at the next boot");
    }
    return true;
}

static bool copy_blank(void)
{
    uint32_t b[64];
    for (uint32_t at = 0; at < s_nvs->size + SECTOR; at += sizeof(b)) {
        if (esp_partition_read(s_keep, at, b, sizeof(b)) != ESP_OK) {
            return false;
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

/* One entry of the copy: written to nvs, or (check) compared with what is there */
static bool entry_do(const nvs_entry_info_t *e, bool check)
{
    nvs_handle_t from, to;
    if (nvs_open_from_partition(KEEP_LABEL, e->namespace_name, NVS_READONLY, &from) != ESP_OK) {
        return false;
    }
    size_t len, len2;
    void *v = entry_get(from, e, &len);
    nvs_close(from);
    bool ok = false;
    if (v && nvs_open(e->namespace_name, check ? NVS_READONLY : NVS_READWRITE, &to) == ESP_OK) {
        if (check) {
            void *w = entry_get(to, e, &len2);
            ok = w && len2 == len && memcmp(v, w, len) == 0;
            free(w);
        } else {
            ok = entry_set(to, e, v, len) == ESP_OK && nvs_commit(to) == ESP_OK;
        }
        nvs_close(to);
    }
    free(v);
    if (!ok) {
        ESP_LOGE(TAG, "%s/%s could not be %s", e->namespace_name, e->key, check ? "read back" : "written again");
    }
    return ok;
}

static bool entries_do(bool check)
{
    nvs_iterator_t it = NULL;
    esp_err_t err = nvs_entry_find(KEEP_LABEL, NULL, NVS_TYPE_ANY, &it);
    bool ok = true;
    while (ok && err == ESP_OK) {
        nvs_entry_info_t e;
        ok = nvs_entry_info(it, &e) == ESP_OK && entry_do(&e, check);
        err = ok ? nvs_entry_next(&it) : ESP_FAIL;
    }
    nvs_release_iterator(it);
    return ok && err == ESP_ERR_NVS_NOT_FOUND;      /* the regular end */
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
    ESP_LOGE(TAG, "NVS has no free page and could not be repaired: nothing is lost, but the password, API tokens and service links "
                  "cannot be changed");
    return open_view(p, NVS_LABEL);
}

/* There is a valid copy: write its entries into an empty nvs. */
static esp_err_t repair(nvs_keep_result_t *result)
{
    if (open_view(s_keep, KEEP_LABEL) == ESP_OK) {
        const bool ok = esp_partition_erase_range(s_nvs, 0, s_nvs->size) == ESP_OK && nvs_flash_init() == ESP_OK && entries_do(false) &&
                        entries_do(true);
        nvs_flash_deinit_partition(KEEP_LABEL);
        if (ok && copy_drop()) {
            ESP_LOGW(TAG, "NVS had no free page: repaired, all entries are back");
            *result = NVS_KEEP_REPAIRED;
            return ESP_OK;
        }
        nvs_flash_deinit();
    }
    uint32_t crc;
    if (raw_copy(s_keep, s_nvs, s_nvs->size, &crc) && copy_drop()) {
        return open_read_only(s_nvs, result);
    }
    return open_read_only(s_keep, result);      /* nvs is not complete: the copy stays, and the next boot goes on here */
}

/* Can the entries fit when one page stays free? If not, do not wear the flash at every boot. */
static bool can_fit(void)
{
    nvs_stats_t st = { 0 };
    bool ok = open_view(s_nvs, NVS_LABEL) == ESP_OK && nvs_get_stats(NVS_LABEL, &st) == ESP_OK;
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
    s_keep = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, KEEP_SUBTYPE, KEEP_LABEL);
    if (s_keep && s_keep->size < s_nvs->size + SECTOR) {
        s_keep = NULL;
    }
    if (s_keep) {
        if (copy_valid()) {
            ESP_LOGW(TAG, "a repair of NVS was interrupted: going on");
            return repair(result);
        }
        if (!copy_blank()) {
            esp_partition_erase_range(s_keep, 0, s_nvs->size + SECTOR);     /* no secrets stay behind */
        }
    }
    esp_err_t err = nvs_flash_init();
    if (err != ESP_ERR_NVS_NO_FREE_PAGES) {
        return err;
    }
    if (s_keep && can_fit() && copy_make()) {
        return repair(result);
    }
    return open_read_only(s_nvs, result);
}
