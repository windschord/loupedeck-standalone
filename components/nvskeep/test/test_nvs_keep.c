/* Host test for nvs_keep.c (REQ-0037): an NVS without a free page keeps every entry, whatever fails and whenever the power goes.
 * The NVS library is the real one. Each boot is a process of its own; the flash is shared memory. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "spi_flash_mmap.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "nvs_keep.h"

#define SECTOR 4096
#define NVS_SECTORS 6

/* ---- flash */
typedef struct {
    uint8_t nvs[8 * SECTOR], keep[8 * SECTOR];
    int ops;            /* writes and erases so far */
    int cut_at;         /* the power goes in the middle of this one (-1: never) */
    int fail_from, fail_to; /* these fail */
    char fail_on;       /* 'n': nvs, 'k': nvs_keep, 'b': both */
    int checks, failed; /* of the children too */
} shared_t;
static shared_t *g;
static esp_partition_t p_nvs = { .type = ESP_PARTITION_TYPE_DATA, .subtype = ESP_PARTITION_SUBTYPE_DATA_NVS, .address = 0,
                                 .size = NVS_SECTORS * SECTOR, .erase_size = SECTOR, .label = "nvs" };
static esp_partition_t p_keep = { .type = ESP_PARTITION_TYPE_DATA, .subtype = 0x40, .address = 0x100000, .size = 8 * SECTOR,
                                  .erase_size = SECTOR, .label = "nvs_keep" };
static bool g_no_keep;

#define CHECK(cond) do { g->checks++; if (!(cond)) { g->failed++; printf("FAIL %s:%d: %s (cut %d, fail %d..%d %c)\n", __FILE__, \
                         __LINE__, #cond, g->cut_at, g->fail_from, g->fail_to, g->fail_on ? g->fail_on : '-'); } } while (0)

uint32_t esp_rom_crc32_le(uint32_t crc, uint8_t const *buf, uint32_t len)
{
    crc = ~crc;
    while (len--) {
        crc ^= *buf++;
        for (int i = 0; i < 8; i++) {
            crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0);
        }
    }
    return ~crc;
}

const esp_partition_t *esp_partition_find_first(esp_partition_type_t type, esp_partition_subtype_t subtype, const char *label)
{
    const esp_partition_t *all[] = { &p_nvs, g_no_keep ? &p_nvs : &p_keep };
    for (int i = 0; i < 2; i++) {
        if (all[i]->type == type && all[i]->subtype == subtype && strcmp(all[i]->label, label) == 0) {
            return all[i];
        }
    }
    return NULL;
}

static uint8_t *mem(const esp_partition_t *p) { return p->address ? g->keep : g->nvs; }

esp_err_t esp_partition_read(const esp_partition_t *p, size_t at, void *dst, size_t size)
{
    if (at > p->size || size > p->size - at) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(dst, mem(p) + at, size);
    return ESP_OK;
}
esp_err_t esp_partition_read_raw(const esp_partition_t *p, size_t at, void *dst, size_t size) { return esp_partition_read(p, at, dst, size); }

/* < 0: an error; else how much of the operation is done before the power goes */
static long op(const esp_partition_t *p, size_t at, size_t size)
{
    if (p->readonly || at > p->size || size > p->size - at) {
        return -1;
    }
    const int n = g->ops++;
    if (n >= g->fail_from && n < g->fail_to && (g->fail_on == 'b' || (g->fail_on == 'k') == (p->address != 0))) {
        return -1;
    }
    return n == g->cut_at ? (long)(size / 2) : (long)size;
}

esp_err_t esp_partition_write(const esp_partition_t *p, size_t at, const void *src, size_t size)
{
    const long n = op(p, at, size);
    for (long i = 0; i < n; i++) {
        mem(p)[at + i] &= ((const uint8_t *)src)[i];        /* a write only clears bits */
    }
    if (n >= 0 && n < (long)size) {
        _exit(77);
    }
    return n < 0 ? ESP_ERR_FLASH_OP_FAIL : ESP_OK;
}
esp_err_t esp_partition_write_raw(const esp_partition_t *p, size_t at, const void *src, size_t size) { return esp_partition_write(p, at, src, size); }

esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t at, size_t size)
{
    if (at % SECTOR || size % SECTOR) {
        return ESP_ERR_INVALID_SIZE;
    }
    const long n = op(p, at, size);
    if (n > 0) {
        memset(mem(p) + at, 0xff, n);
    }
    if (n >= 0 && n < (long)size) {
        _exit(77);
    }
    return n < 0 ? ESP_ERR_FLASH_OP_FAIL : ESP_OK;
}

/* ---- what is stored */
static char g_blob[1500], g_str[700];

static void values_init(void)
{
    for (size_t i = 0; i < sizeof(g_blob); i++) {
        g_blob[i] = (char)(i * 7);
    }
    memset(g_str, 't', sizeof(g_str) - 1);
}

static void put_values(void)
{
    nvs_handle_t h;
    CHECK(nvs_open("auth", NVS_READWRITE, &h) == ESP_OK);
    CHECK(nvs_set_blob(h, "rec", g_blob, sizeof(g_blob)) == ESP_OK && nvs_set_u8(h, "ops_open", 1) == ESP_OK);
    nvs_close(h);
    CHECK(nvs_open("svc_spotify", NVS_READWRITE, &h) == ESP_OK);
    CHECK(nvs_set_str(h, "refresh", g_str) == ESP_OK && nvs_set_str(h, "empty", "") == ESP_OK && nvs_set_blob(h, "none", "", 0) == ESP_OK);
    nvs_close(h);
    CHECK(nvs_open("types", NVS_READWRITE, &h) == ESP_OK);
    CHECK(nvs_set_i8(h, "i8", -8) == ESP_OK && nvs_set_u16(h, "u16", 65535) == ESP_OK && nvs_set_i16(h, "i16", -16000) == ESP_OK);
    CHECK(nvs_set_u32(h, "u32", 4000000000u) == ESP_OK && nvs_set_i32(h, "i32", -2000000000) == ESP_OK);
    CHECK(nvs_set_u64(h, "u64", UINT64_MAX) == ESP_OK && nvs_set_i64(h, "i64", INT64_MIN) == ESP_OK);
    nvs_close(h);
}

static bool have_values(void)
{
    nvs_handle_t h;
    char b[sizeof(g_blob) + 1];
    size_t n = sizeof(b);
    uint8_t u8 = 0;
    if (nvs_open("auth", NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_get_blob(h, "rec", b, &n) == ESP_OK && n == sizeof(g_blob) && memcmp(b, g_blob, n) == 0;
    ok = ok && nvs_get_u8(h, "ops_open", &u8) == ESP_OK && u8 == 1;
    nvs_close(h);
    if (!ok || nvs_open("svc_spotify", NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    n = sizeof(b);
    ok = nvs_get_str(h, "refresh", b, &n) == ESP_OK && strcmp(b, g_str) == 0;
    n = sizeof(b);
    ok = ok && nvs_get_str(h, "empty", b, &n) == ESP_OK && b[0] == 0;
    n = sizeof(b);
    ok = ok && nvs_get_blob(h, "none", b, &n) == ESP_OK && n == 0;
    nvs_close(h);
    if (!ok || nvs_open("types", NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    int8_t i8; uint16_t u16; int16_t i16; uint32_t u32; int32_t i32; uint64_t u64; int64_t i64;
    ok = nvs_get_i8(h, "i8", &i8) == ESP_OK && i8 == -8 && nvs_get_u16(h, "u16", &u16) == ESP_OK && u16 == 65535 &&
         nvs_get_i16(h, "i16", &i16) == ESP_OK && i16 == -16000 && nvs_get_u32(h, "u32", &u32) == ESP_OK && u32 == 4000000000u &&
         nvs_get_i32(h, "i32", &i32) == ESP_OK && i32 == -2000000000 && nvs_get_u64(h, "u64", &u64) == ESP_OK && u64 == UINT64_MAX &&
         nvs_get_i64(h, "i64", &i64) == ESP_OK && i64 == INT64_MIN;
    nvs_close(h);
    return ok;
}

static bool writable(void)
{
    nvs_handle_t h;
    uint32_t v = 0;
    if (nvs_open("new", NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_set_u32(h, "x", 5) == ESP_OK && nvs_commit(h) == ESP_OK && nvs_get_u32(h, "x", &v) == ESP_OK && v == 5;
    nvs_close(h);
    return ok;
}

/* ---- boots */
static int in_child(void (*fn)(void))
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        fn();
        fflush(stdout);
        _exit(0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    const int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128;
    CHECK(code == 0 || (code == 77 && g->cut_at >= 0));
    return code;
}

static void flash_ok(void)
{
    g->ops = 0;
    g->cut_at = -1;
    g->fail_from = g->fail_to = 0;
    g->fail_on = 0;
}

static bool all(const uint8_t *p, size_t n, uint8_t v)
{
    for (size_t i = 0; i < n; i++) {
        if (p[i] != v) {
            return false;
        }
    }
    return true;
}
static bool keep_blank(void) { return all(g->keep, sizeof(g->keep), 0xff); }

static nvs_keep_result_t g_want;
static void boot_want(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK && r == g_want);
    CHECK(have_values() && writable() == (r != NVS_KEEP_READ_ONLY));
}
static void boot_any(void)      /* it may not be repairable now, but nothing is missing */
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK);
    CHECK(have_values());
}
static void boot_last(void)     /* the flash works: after it nothing is left of the repair */
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK && r != NVS_KEEP_READ_ONLY);
    CHECK(have_values() && writable());
}

/* ---- how it comes to no free page: the library used 6 of 7 sectors, and then there are only 6 */
static bool g_really_full;
static void fill(void)
{
    p_nvs.size = (NVS_SECTORS + 1) * SECTOR;
    CHECK(nvs_flash_init() == ESP_OK);
    put_values();
    nvs_handle_t h;
    CHECK(nvs_open("crashlog", NVS_READWRITE, &h) == ESP_OK);
    for (uint32_t i = 0; i < 5000 && all(g->nvs + (NVS_SECTORS - 1) * SECTOR, 32, 0xff); i++) {
        char key[16];
        snprintf(key, sizeof(key), "k%u", g_really_full ? (unsigned)i : (unsigned)(i % 20));
        CHECK(nvs_set_u32(h, key, i) == ESP_OK);
    }
    if (g_really_full) {
        for (uint32_t i = 0; i < 100; i++) {
            char key[16];
            snprintf(key, sizeof(key), "m%u", (unsigned)i);
            CHECK(nvs_set_u32(h, key, i) == ESP_OK);
        }
    }
    nvs_close(h);
    CHECK(have_values());
}

static uint8_t g_full[8 * SECTOR];
static void no_free_page(void)
{
    nvs_keep_result_t r = NVS_KEEP_AS_IS;
    (void)r;
    CHECK(nvs_flash_init() == ESP_ERR_NVS_NO_FREE_PAGES);
}
static void full_nvs(bool really)
{
    flash_ok();
    memset(g->nvs, 0xff, sizeof(g->nvs));
    memset(g->keep, 0xff, sizeof(g->keep));
    g_really_full = really;
    in_child(fill);
    CHECK(all(g->nvs + NVS_SECTORS * SECTOR, SECTOR, 0xff));
    in_child(no_free_page);
    memcpy(g_full, g->nvs, sizeof(g_full));
    flash_ok();
}
static void again(void)
{
    flash_ok();
    memcpy(g->nvs, g_full, sizeof(g_full));
    memset(g->keep, 0xff, sizeof(g->keep));
}

/* ---- tests */
static void first_boot(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK && r == NVS_KEEP_AS_IS);
    put_values();
}

static void test_normal(void)
{
    flash_ok();
    memset(g->nvs, 0xff, sizeof(g->nvs));
    memset(g->keep, 0xff, sizeof(g->keep));
    in_child(first_boot);
    uint8_t before[sizeof(g->nvs)];
    memcpy(before, g->nvs, sizeof(before));
    g->ops = 0;
    in_child(boot_any);
    CHECK(g->ops == 0 && memcmp(before, g->nvs, sizeof(before)) == 0 && keep_blank());
    /* something without a mark, e.g. of a copy that was not finished: secrets do not stay */
    memcpy(g->keep, g->nvs, SECTOR);
    in_child(boot_any);
    CHECK(keep_blank() && memcmp(before, g->nvs, sizeof(before)) == 0);
}

static void test_repair(void)
{
    full_nvs(false);
    g_want = NVS_KEEP_REPAIRED;
    in_child(boot_want);
    CHECK(keep_blank());
    g_want = NVS_KEEP_AS_IS;
    in_child(boot_want);
}

/* The power goes at every write and erase; then again at some of those of the next boot. */
static void test_power_cut(void)
{
    full_nvs(false);
    in_child(boot_any);
    const int n = g->ops;
    CHECK(n > 50);
    for (int cut = 0; cut < n; cut++) {
        for (int cut2 = -1; cut2 < n; cut2 += cut2 < 0 ? 1 + cut % 13 : 61) {
            again();
            g->cut_at = cut;
            CHECK(in_child(boot_any) == 77);
            if (cut2 >= 0) {
                g->ops = 0;
                g->cut_at = cut2;
                in_child(boot_any);
            }
            flash_ok();
            in_child(boot_last);
            CHECK(keep_blank());
        }
    }
}

/* Writes and erases fail: one, or all from there on */
static void test_errors(void)
{
    full_nvs(false);
    in_child(boot_any);
    const int n = g->ops;
    static const char on[] = { 'n', 'k', 'b' };
    for (int from = 0; from < n; from++) {
        for (int w = 0; w < 6; w++) {
            again();
            g->fail_from = from;
            g->fail_to = w < 3 ? from + 1 : 1000000;
            g->fail_on = on[w % 3];
            in_child(boot_any);
            in_child(boot_any);         /* still broken, if it is */
            flash_ok();
            in_child(boot_last);
            CHECK(keep_blank());
        }
    }
}

/* No room for a copy, or no use in one: only to be read, and as it was */
static void test_read_only(void)
{
    full_nvs(false);
    g_want = NVS_KEEP_READ_ONLY;
    g_no_keep = true;       /* the partition table is still the old one */
    in_child(boot_want);
    CHECK(g->ops == 0 && memcmp(g_full, g->nvs, sizeof(g_full)) == 0);
    g_no_keep = false;
    p_keep.size = NVS_SECTORS * SECTOR;
    in_child(boot_want);
    CHECK(g->ops == 0 && memcmp(g_full, g->nvs, sizeof(g_full)) == 0);
    p_keep.size = 8 * SECTOR;
    full_nvs(true);
    in_child(boot_want);
    CHECK(g->ops == 0 && memcmp(g_full, g->nvs, sizeof(g_full)) == 0 && keep_blank());
}

static void newer(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_ERR_NVS_NEW_VERSION_FOUND && r == NVS_KEEP_AS_IS);
}
static void test_newer_version(void)
{
    full_nvs(false);
    g->nvs[8] = 0xfd;       /* the version in the page header, then its CRC */
    const uint32_t crc = esp_rom_crc32_le(UINT32_MAX, g->nvs + 4, 24);
    memcpy(g->nvs + 28, &crc, 4);
    memcpy(g_full, g->nvs, sizeof(g_full));
    in_child(newer);
    CHECK(g->ops == 0 && memcmp(g_full, g->nvs, sizeof(g_full)) == 0);
}

int main(void)
{
    g = mmap(NULL, sizeof(*g), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (g == MAP_FAILED) {
        return 1;
    }
    values_init();
    test_normal();
    test_repair();
    test_power_cut();
    test_errors();
    test_read_only();
    test_newer_version();
    printf("test_nvs_keep: %d checks, %d failed\n", g->checks, g->failed);
    return g->failed != 0;
}
