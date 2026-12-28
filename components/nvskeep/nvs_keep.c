#include "nvs_keep_priv.h"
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
static esp_partition_t s_view, s_keep_view;         /* the NVS library keeps pointers to them */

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

static bool part_blank(const esp_partition_t *p, uint32_t size, bool *blank)
{
    uint32_t b[64];
    *blank = true;
    for (uint32_t at = 0; *blank && at < size; at += sizeof(b)) {
        if (esp_partition_read(p, at, b, sizeof(b)) != ESP_OK) {
            return false;
        }
        for (size_t i = 0; i < sizeof(b) / sizeof(b[0]); i++) {
            *blank = *blank && b[i] == UINT32_MAX;
        }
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

static uint32_t s_entries, s_crc;       /* of the copy, if it is valid */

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
    s_crc = m.crc;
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

/* ---- entries */

/* The value of any type as bytes (to be freed) */
static esp_err_t entry_get(nvs_handle_t h, const nvs_entry_info_t *e, void **value, size_t *len)
{
    esp_err_t err = ESP_OK;
    *len = (size_t)(e->type & 0x0f);        /* U8 0x01 .. I64 0x18 */
    if (e->type == NVS_TYPE_STR) {
        err = nvs_get_str(h, e->key, NULL, len);
    } else if (e->type == NVS_TYPE_BLOB) {
        err = nvs_get_blob(h, e->key, NULL, len);
    }
    if (err != ESP_OK) {
        return err;
    }
    void *v = calloc(1, *len + 1);
    if (!v) {
        return ESP_ERR_NO_MEM;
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
        return err;
    }
    *value = v;
    return ESP_OK;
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

static bool s_unsure;       /* something could not be read, which does not mean that it is not there */

static void *entry_read(const char *part, const nvs_entry_info_t *e, size_t *len)
{
    nvs_handle_t h;
    void *v = NULL;
    esp_err_t err = nvs_open_from_partition(part, e->namespace_name, NVS_READONLY, &h);
    if (err == ESP_OK) {
        err = entry_get(h, e, &v, len);
        nvs_close(h);
    }
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        s_unsure = true;
    }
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

static bool entry_add(const nvs_entry_info_t *e)
{
    s_unsure = false;
    return entry_there(e) || (!s_unsure && entry_write(e));
}

/* Of nvs: it is in the copy, with this value */
static bool entry_from_copy(const nvs_entry_info_t *e) { return entry_same(e) || !entry_there(e); }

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

/* The library does not report every read, write or erase that fails, above all not while it tidies up in nvs_flash_init(): it goes
 * on with what it has in RAM, which is not what is in the flash. Entries then seem not to be there, are removed as left over, or are
 * damaged by the next write. So all of them are watched (--wrap in CMakeLists.txt): after a failure the library cannot write any
 * more until NVS is opened again. */
static volatile bool s_failed, s_open;

static esp_err_t watch(const esp_partition_t *p, esp_err_t err)
{
    if (err != ESP_OK && s_nvs && p->address == s_nvs->address) {
        s_failed = true;
    }
    return err;
}
static bool blocked(const esp_partition_t *p) { return s_open && s_failed && p->address == s_nvs->address; }

/* Tidying up is also needed to read what an interrupted write left. In a view it is only done in the library's RAM. */
static bool is_view(const esp_partition_t *p) { return p == &s_view || p == &s_keep_view; }

/* While the library moves the entries of a page (state "freeing") to a new one, they are in both. It then empties the new page and
 * starts again, but not if the partition is read-only: values in several pieces would seem to be damaged. So in the view of nvs the
 * new page is empty. */
/* The header of a page: state, then 24 bytes and their CRC. The library uses no other page, like one that is partly erased */
static bool page_used(const uint32_t h[8])
{
    return h[0] != UINT32_MAX && h[7] == esp_rom_crc32_le(UINT32_MAX, (const uint8_t *)&h[1], 24);
}

#define PAGE_ACTIVE  0xfffffffeu
#define PAGE_FREEING 0xfffffff8u
static size_t s_hidden = SIZE_MAX;      /* offset of that page in s_view */

static esp_err_t find_hidden(const esp_partition_t *p, size_t size)
{
    size_t active = SIZE_MAX;
    bool freeing = false;
    s_hidden = SIZE_MAX;
    for (size_t at = 0; at < size; at += SECTOR) {
        uint32_t h[8];
        const esp_err_t err = esp_partition_read_raw(p, at, h, sizeof(h));
        if (err != ESP_OK) {
            return err;
        }
        active = page_used(h) && h[0] == PAGE_ACTIVE ? at : active;
        freeing = freeing || (page_used(h) && h[0] == PAGE_FREEING);
    }
    s_hidden = freeing ? active : SIZE_MAX;
    return ESP_OK;
}

static esp_err_t seen(const esp_partition_t *p, size_t at, void *to, size_t size, esp_err_t err)
{
    if (p == &s_view && s_hidden != SIZE_MAX && at / SECTOR == s_hidden / SECTOR) {
        memset(to, 0xff, size);
    }
    return watch(p, err);
}

#define WRAP(name, ...) \
    esp_err_t __real_##name(const esp_partition_t *p, size_t at, __VA_ARGS__); \
    esp_err_t __wrap_##name(const esp_partition_t *p, size_t at, __VA_ARGS__); \
    esp_err_t __wrap_##name(const esp_partition_t *p, size_t at, __VA_ARGS__)
WRAP(esp_partition_read, void *to, size_t size) { return seen(p, at, to, size, __real_esp_partition_read(p, at, to, size)); }
WRAP(esp_partition_read_raw, void *to, size_t size) { return seen(p, at, to, size, __real_esp_partition_read_raw(p, at, to, size)); }
WRAP(esp_partition_write, const void *from, size_t size)
{
    return is_view(p) ? ESP_OK : blocked(p) ? ESP_FAIL : watch(p, __real_esp_partition_write(p, at, from, size));
}
WRAP(esp_partition_write_raw, const void *from, size_t size)
{
    return is_view(p) ? ESP_OK : blocked(p) ? ESP_FAIL : watch(p, __real_esp_partition_write_raw(p, at, from, size));
}
WRAP(esp_partition_erase_range, size_t size)
{
    return is_view(p) ? ESP_OK : blocked(p) ? ESP_FAIL : watch(p, __real_esp_partition_erase_range(p, at, size));
}

bool nvs_keep_failed(void) { return s_failed; }

static void nvs_close_all(void)
{
    nvs_flash_deinit();
    s_open = false;
}

static esp_err_t nvs_init(void)
{
    s_failed = false;
    s_open = true;
    const esp_err_t err = nvs_flash_init();
    return err == ESP_OK && s_failed ? ESP_FAIL : err;
}

/* As at the next boot: what the library has in RAM may be better than what is in the flash */
static bool reopen(void)
{
    nvs_close_all();
    return nvs_init() == ESP_OK;
}

/* In nvs: the crc of a copy that is completely in nvs again, but could not be erased. Nothing is added from it any more: what is
 * missing was deleted since then. */
#define DONE_KEY "done"

/* s_unsure: it could not be read. The library can also go on without an entry that it could not read, so look twice. */
static bool done_get(void)
{
    s_unsure = false;
    for (int i = 0; i < 2; i++) {
        nvs_handle_t h;
        uint32_t crc = 0;
        esp_err_t err = i == 0 || reopen() ? nvs_open(KEEP_LABEL, NVS_READONLY, &h) : ESP_FAIL;
        if (err == ESP_OK) {
            err = nvs_get_u32(h, DONE_KEY, &crc);
            nvs_close(h);
        }
        if (err == ESP_OK) {
            return crc == s_crc;
        }
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            s_unsure = true;
            return false;
        }
    }
    return false;
}

static bool done_set(bool done)
{
    nvs_handle_t h;
    if (nvs_open(KEEP_LABEL, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    const bool ok = (done ? nvs_set_u32(h, DONE_KEY, s_crc) : nvs_erase_key(h, DONE_KEY)) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

/* ---- */

/* The sectors of nvs in p, not to be written, under the given name. NVS can be read without a free page. */
static esp_err_t open_view(const esp_partition_t *p, const char *label)
{
    esp_partition_t *v = strcmp(label, KEEP_LABEL) == 0 ? &s_keep_view : &s_view;
    *v = *p;
    v->size = s_nvs->size;
    v->readonly = true;
    strcpy(v->label, label);
    if (v == &s_view) {
        const esp_err_t err = find_hidden(p, v->size);
        if (err != ESP_OK) {
            return err;
        }
    }
    return nvs_flash_init_partition_ptr(v);
}

static esp_err_t open_read_only(const esp_partition_t *p, nvs_keep_result_t *result)
{
    *result = NVS_KEEP_READ_ONLY;
    ESP_LOGE(TAG, "NVS could not be repaired or written and is only read: nothing was erased, but changes of the password, API tokens "
                  "and service links are refused until it can");
    s_failed = false;       /* a view is right whatever failed before */
    const esp_err_t err = open_view(p, NVS_LABEL);
    return err == ESP_OK && s_failed ? ESP_FAIL : err;
}

/* While the copy stays and would be added again, nvs must not take changes: what the user deletes would come back. */
static bool nvs_read_only(nvs_keep_result_t *result)
{
    for (int i = 0; i < 3; i++) {
        nvs_close_all();
        if (open_read_only(s_nvs, result) == ESP_OK) {
            return true;
        }
        reopen();       /* the library may have to tidy up first */
    }
    nvs_close_all();
    return false;
}

typedef enum {
    NVS_EMPTY,      /* or as it was before the repair: it may be erased */
    NVS_USED,       /* by the repair, or since then by another firmware, which does not know the copy: nothing in it may be lost */
    NVS_UNUSABLE,
    NVS_NEWER,      /* ESP_ERR_NVS_NEW_VERSION_FOUND */
} nvs_now_t;

/* Is there nothing in nvs that is not in the copy too? So it is until the repair writes entries: as it was, or partly erased,
 * which only sets bits. Whatever writes to NVS clears bits: also deleting an entry does.
 * Adding to what is left of a partly erased nvs could mix up the namespaces, whose numbers are in one of its sectors. */
static bool nvs_nothing_new(bool *nothing)
{
    uint32_t b[64], c[64];
    bool used = false;
    *nothing = true;
    for (uint32_t at = 0; *nothing && at < s_nvs->size; at += sizeof(b)) {
        if (esp_partition_read(s_nvs, at, b, sizeof(b)) != ESP_OK || esp_partition_read(s_keep, at, c, sizeof(c)) != ESP_OK) {
            return false;
        }
        if (at % SECTOR == 0) {
            used = page_used(b);
        }
        for (size_t i = 0; used && i < sizeof(b) / sizeof(b[0]); i++) {
            *nothing = *nothing && (b[i] & c[i]) == c[i];
        }
    }
    return true;
}

/* After an interrupted repair. NVS_USED: it is open. */
static nvs_now_t nvs_now(void)
{
    bool nothing;
    if (!nvs_nothing_new(&nothing)) {
        return NVS_UNUSABLE;
    }
    if (nothing) {
        return NVS_EMPTY;
    }
    for (int i = 0; i < 3; i++) {
        const esp_err_t err = nvs_init();
        if (err == ESP_OK) {
            return NVS_USED;
        }
        if (err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
            return NVS_NEWER;
        }
        nvs_close_all();
    }
    return NVS_UNUSABLE;
}

/* There is a valid copy: write its entries into an empty nvs, or add what is missing in one that is used (what is there is as
 * good or newer). */
static esp_err_t repair(bool resumed, nvs_keep_result_t *result)
{
    esp_err_t err = open_view(s_keep, KEEP_LABEL);
    if (err != ESP_OK) {
        return err;     /* no memory: nothing has changed, the next boot goes on here */
    }
    const nvs_now_t now = resumed ? nvs_now() : NVS_EMPTY;
    if (now == NVS_USED && done_get()) {
        nvs_flash_deinit_partition(KEEP_LABEL);
        if (copy_drop()) {
            done_set(false);
        }
        return ESP_OK;
    }
    const bool may_be_done = now == NVS_USED && s_unsure;       /* then nothing may be added */
    bool ok = !may_be_done && copy_all(NULL);
    if (now == NVS_EMPTY) {
        ok = ok && esp_partition_erase_range(s_nvs, 0, s_nvs->size) == ESP_OK && nvs_init() == ESP_OK && copy_all(entry_write) &&
             reopen() && copy_all(entry_same);
    } else if (now == NVS_USED && !may_be_done) {
        for (int i = 0; i < 3; i++) {
            if (ok && copy_all(entry_add) && reopen() && copy_all(entry_there)) {
                break;
            }
            ok = i < 2 && reopen();
        }
    }
    if (now == NVS_NEWER) {
        nvs_flash_deinit_partition(KEEP_LABEL);
        return ESP_ERR_NVS_NEW_VERSION_FOUND;
    }
    if (ok && now != NVS_UNUSABLE) {
        nvs_flash_deinit_partition(KEEP_LABEL);
        if (!copy_drop() && !done_set(true)) {      /* what is deleted from now on would come back at the next boot */
            return nvs_read_only(result) ? ESP_OK : open_read_only(s_keep, result);
        }
        ESP_LOGW(TAG, "NVS had no free page: repaired, all entries are back");
        *result = NVS_KEEP_REPAIRED;
        return ESP_OK;
    }
    if (now != NVS_EMPTY) {
        ESP_LOGE(TAG, "the interrupted repair could not be finished; tried again at the next boot");
        bool open = nvs_read_only(result);
        uint32_t n;
        if (!open) {
            /* The copy may hold what was deleted since. So it is only shown if nvs can be read, but the library cannot open it. */
            if (may_be_done || !part_crc(s_nvs, s_nvs->size, &n)) {
                nvs_flash_deinit_partition(KEEP_LABEL);
                return ESP_FAIL;        /* the device restarts and looks again */
            }
            open = nvs_read_only(result);
        }
        s_unsure = false;
        if (open && (!entries_all(NVS_LABEL, entry_from_copy, &n) || s_unsure)) {
            nvs_flash_deinit_partition(KEEP_LABEL);
            return ESP_OK;      /* not the copy: an old password must not work again after a new one was set */
        }
    }
    nvs_flash_deinit_partition(KEEP_LABEL);
    nvs_close_all();
    uint32_t crc;
    if (now == NVS_EMPTY && raw_copy(s_keep, s_nvs, s_nvs->size, &crc) && copy_drop()) {
        return open_read_only(s_nvs, result);
    }
    return open_read_only(s_keep, result);      /* the copy stays, and the next boot goes on here */
}

/* Can the entries fit when one page stays free? If not, do not wear the flash at every boot. */
static bool can_fit(uint32_t *entries)
{
    nvs_stats_t st = { 0 };
    bool ok = open_view(s_nvs, NVS_LABEL) == ESP_OK && nvs_get_stats(NVS_LABEL, &st) == ESP_OK && entries_all(NVS_LABEL, NULL, entries);
    nvs_close_all();
    return ok && st.used_entries <= (s_nvs->size / SECTOR - 1) * PAGE_ENTRIES;
}

static bool s_read_only;

bool nvs_keep_is_view(void)
{
    return s_read_only;
}

static esp_err_t start(nvs_keep_result_t *result)
{
    *result = NVS_KEEP_AS_IS;
    s_nvs = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, NVS_LABEL);
    if (!s_nvs) {
        return nvs_flash_init();     /* says why */
    }
    s_keep = esp_partition_find_first(KEEP_TYPE, KEEP_SUBTYPE, KEEP_LABEL);
    if (s_keep && s_keep->size < s_nvs->size + SECTOR) {
        s_keep = NULL;
    }
    if (s_keep) {
        bool blank;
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
            if (part_blank(s_keep, s_nvs->size + SECTOR, &blank) && !blank) {
                esp_partition_erase_range(s_keep, 0, s_nvs->size + SECTOR);     /* no secrets stay behind */
            }
            break;
        }
    }
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 3; i++) {
        err = nvs_init();
        if (err == ESP_ERR_NVS_NO_FREE_PAGES) {
            break;
        }
        if (err == ESP_OK || err == ESP_ERR_NVS_NEW_VERSION_FOUND || err == ESP_ERR_NO_MEM) {
            return err;
        }
        nvs_close_all();
    }
    if (err != ESP_ERR_NVS_NO_FREE_PAGES) {     /* the flash fails: what is there can still be read */
        return open_read_only(s_nvs, result);
    }
    uint32_t entries;
    if (s_keep && can_fit(&entries) && copy_make(entries)) {
        return repair(false, result);
    }
    return open_read_only(s_nvs, result);
}

esp_err_t nvs_keep_open(nvs_keep_result_t *result)
{
    nvs_close_all();
    const esp_err_t err = start(result);
    s_read_only = err == ESP_OK && *result == NVS_KEEP_READ_ONLY;
    return err;
}
