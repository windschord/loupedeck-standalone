/* Host test for nvs_keep.c (REQ-0037): an NVS without a free page keeps every entry, whatever fails and whenever the power goes;
 * and for nvs_save.c (REQ-0037, REQ-0055): a save that failed changes nothing, also after a restart.
 * The NVS library is the real one. Each boot is a process of its own; the flash is shared memory. */
#include <errno.h>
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
    int fail_too;       /* and this one, if not 0 */
    int fail_rate;      /* and one of so many, if not 0 */
    char fail_on;       /* 'n': nvs, 'k': nvs_keep, 'b': both */
    bool erase_failed;  /* the first of these was an erase */
    bool then_blind;    /* from the first of these on, nvs cannot be read either */
    int cut_part;       /* of 48: how much of the operation is done then; 0: half */
    int nvs_erased;     /* the operation that erased all of nvs */
    int wrong_at;       /* this write says it worked, but a bit is wrong */
    int reads;          /* so far, of the partition read_on */
    int read_from, read_to; /* these fail */
    char read_on;
    int allocs, alloc_fail, alloc_n;    /* so many of nvs_keep.c fail from this one on */
    int checks, failed; /* of the children too */
    char now[80];       /* what is tried, for the messages */
} shared_t;
static shared_t *g;
static esp_partition_t p_nvs = { .type = ESP_PARTITION_TYPE_DATA, .subtype = ESP_PARTITION_SUBTYPE_DATA_NVS, .address = 0,
                                 .size = NVS_SECTORS * SECTOR, .erase_size = SECTOR, .label = "nvs" };
static esp_partition_t p_keep = { .type = 0x40, .subtype = 0, .address = 0x100000, .size = 8 * SECTOR,
                                  .erase_size = SECTOR, .label = "nvs_keep" };
static bool g_no_keep;

#define CHECK(cond) do { g->checks++; if (!(cond)) { g->failed++; printf("FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, \
                         #cond, g->now); } } while (0)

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

void *test_calloc(size_t n, size_t size);
void *test_calloc(size_t n, size_t size) { const int k = g->allocs++; return k >= g->alloc_fail && k < g->alloc_fail + g->alloc_n ? NULL : calloc(n, size); }

esp_err_t esp_partition_read(const esp_partition_t *p, size_t at, void *dst, size_t size)
{
    if (at > p->size || size > p->size - at) {
        return ESP_ERR_INVALID_SIZE;
    }
    if ((g->read_on == 'k') == (p->address != 0)) {
        const int n = g->reads++;
        if (n >= g->read_from && n < g->read_to) {
            return ESP_ERR_FLASH_OP_FAIL;
        }
    }
    memcpy(dst, mem(p) + at, size);
    return ESP_OK;
}
esp_err_t esp_partition_read_raw(const esp_partition_t *p, size_t at, void *dst, size_t size) { return esp_partition_read(p, at, dst, size); }

static unsigned s_seed;
static unsigned rnd(unsigned n) { return (s_seed = s_seed * 1103515245u + 12345u) / 65536 % n; }

/* < 0: an error; else how much of the operation is done before the power goes */
static long op(const esp_partition_t *p, size_t at, size_t size)
{
    if (at > p->size || size > p->size - at) {
        return -1;
    }
    const int n = g->ops++;
    if (((n >= g->fail_from && n < g->fail_to) || (g->fail_too && n == g->fail_too) || (g->fail_rate && rnd((unsigned)g->fail_rate) == 0)) &&
        (g->fail_on == 'b' || (g->fail_on == 'k') == (p->address != 0))) {
        if (g->then_blind) {
            g->read_from = 0;
            g->read_to = 1 << 30;
        }
        return -1;
    }
    return n != g->cut_at ? (long)size : (long)(g->cut_part ? size * (size_t)g->cut_part / 48 : size / 2);
}

esp_err_t esp_partition_write(const esp_partition_t *p, size_t at, const void *src, size_t size)
{
    if (p->readonly) {
        return ESP_ERR_NOT_ALLOWED;
    }
    const long n = op(p, at, size);
    for (long i = 0; i < n; i++) {
        mem(p)[at + i] &= ((const uint8_t *)src)[i];        /* a write only clears bits */
    }
    if (n > 0 && g->ops - 1 == g->wrong_at) {
        mem(p)[at + n / 2] ^= 0x04;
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
    if (p->readonly) {
        return ESP_ERR_NOT_ALLOWED;
    }
    if (p == &p_nvs && size == NVS_SECTORS * SECTOR) {
        g->nvs_erased = g->ops;
    }
    const long n = op(p, at, size);
    g->erase_failed = g->erase_failed || (n < 0 && g->ops - 1 == g->fail_from);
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
    /* these numbers of namespaces are not in the order of their entries */
    nvs_handle_t h2;
    CHECK(nvs_open("svc_b", NVS_READWRITE, &h) == ESP_OK && nvs_open("svc_a", NVS_READWRITE, &h2) == ESP_OK);
    nvs_close(h);
    nvs_close(h2);
}

/* The same keys in two namespaces: the second one would be found where a new namespace got the number of another */
static void put_same_keys(void)
{
    nvs_handle_t h, h2;
    CHECK(nvs_open("svc_b", NVS_READWRITE, &h) == ESP_OK && nvs_open("svc_a", NVS_READWRITE, &h2) == ESP_OK);
    CHECK(nvs_set_str(h2, "client_id", "a") == ESP_OK && nvs_set_str(h, "client_id", "b") == ESP_OK);
    CHECK(nvs_set_str(h2, "refresh", "of a") == ESP_OK && nvs_set_str(h, "refresh", "of b") == ESP_OK);
    nvs_close(h);
    nvs_close(h2);
}

static bool has_str(const char *ns, const char *key, const char *want)
{
    nvs_handle_t h;
    char b[16];
    size_t n = sizeof(b);
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    const bool ok = nvs_get_str(h, key, b, &n) == ESP_OK && strcmp(b, want) == 0;
    nvs_close(h);
    return ok;
}

static bool have_values(void)
{
    if (!has_str("svc_a", "client_id", "a") || !has_str("svc_b", "client_id", "b") || !has_str("svc_a", "refresh", "of a") ||
        !has_str("svc_b", "refresh", "of b")) {
        return false;
    }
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
    pid_t got = -1;
    while (pid > 0 && (got = waitpid(pid, &st, 0)) < 0 && errno == EINTR) {
    }
    const int code = pid > 0 && got == pid && WIFEXITED(st) ? WEXITSTATUS(st) : 128;
    CHECK(code == 0 || (code == 77 && g->cut_at >= 0));
    return code;
}

static void flash_ok(void)
{
    g->ops = 0;
    g->cut_at = -1;
    g->cut_part = 0;
    g->fail_from = g->fail_to = g->fail_too = g->fail_rate = 0;
    g->fail_on = 0;
    g->then_blind = g->erase_failed = false;
    g->wrong_at = -1;
    g->reads = g->read_from = g->read_to = 0;
    g->read_on = 0;
    g->allocs = 0;
    g->alloc_fail = g->alloc_n = 0;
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
    CHECK(nvs_keep_read_only() == (r == NVS_KEEP_READ_ONLY));
}
static void boot_any(void)      /* it may not be repairable now, but nothing is missing */
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK);
    CHECK(have_values());
}
static void boot_reads(void)    /* with read errors the boot may also fail as a whole (the device restarts) */
{
    nvs_keep_result_t r;
    const esp_err_t err = nvs_keep_init(&r);
    g->read_from = g->read_to = 0;
    if (err != ESP_OK) {
        _exit(0);
    }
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
        if (i == 400) {
            put_same_keys();        /* not in the sector with the namespaces */
        }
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
    strcpy(g->now, "-");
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
static void again(const char *what, int a, int b)
{
    snprintf(g->now, sizeof(g->now), "%s %d %d", what, a, b);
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
    put_same_keys();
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
            again("cut", cut, cut2);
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

/* The power goes while nvs is erased, also within a sector: no entry may end up in another namespace */
static void test_partly_erased(void)
{
    full_nvs(false);
    in_child(boot_any);
    const int erase = g->nvs_erased;
    for (int part = 1; part < 48; part++) {
        for (int kind = 0; kind < 5; kind++) {
            again("partly erased", part, kind);
            g->cut_at = erase;
            g->cut_part = part;
            CHECK(in_child(boot_any) == 77);
            flash_ok();
            if (kind == 1) {        /* the last sector was not quite erased yet, or is something else than a page */
                memset(g->nvs + part / 8 * SECTOR, 0x5a, 64);
            }
            if (kind >= 3) {        /* a page with some bits erased, in one entry or everywhere but in the header */
                uint8_t *page = g->nvs + (part + 7) / 8 * SECTOR;
                for (int i = 32; page < g->nvs + NVS_SECTORS * SECTOR && i < SECTOR; i++) {
                    if (kind == 4 || (i >= 64 + part % 8 * 32 && i < 96 + part % 8 * 32)) {
                        page[i] |= kind == 3 ? 0xff : (uint8_t)(i * 37 + part);
                    }
                }
            }
            if (kind == 2) {        /* and this time nvs cannot be written */
                g->fail_to = 1000000;
                g->fail_on = 'n';
                in_child(boot_any);
                flash_ok();
            }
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
            again("fail", from, w);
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

/* The entries cannot be written again (only the first try of the library fails): the sectors are put back */
static void test_put_back(void)
{
    full_nvs(false);
    in_child(boot_any);
    const int n = g->ops;
    int back = 0;
    for (int from = 0; from < n; from++) {
        again("put back", from, 0);
        g->fail_from = from;
        g->fail_to = from + 1;
        g->fail_on = 'n';
        in_child(boot_any);
        const bool same = memcmp(g_full, g->nvs, NVS_SECTORS * SECTOR) == 0;
        back += same && keep_blank();
        CHECK(!keep_blank() || same || from == 0 || g->ops >= n - 5);
    }
    CHECK(back > 20);
}

/* A write that says it worked but did not: found when it is read again */
static void test_wrong_writes(void)
{
    full_nvs(false);
    in_child(boot_any);
    const int n = g->ops;
    for (int at = 0; at < n; at++) {
        again("wrong", at, 0);
        g->wrong_at = at;
        in_child(boot_any);
        in_child(boot_any);
        flash_ok();
        in_child(boot_last);
    }
}

/* Reads fail, in a normal repair and after an interrupted one */
static void test_read_errors(void)
{
    static const char on[] = { 'n', 'k' };
    full_nvs(false);
    in_child(boot_any);
    const int n = g->ops;
    for (int cut = -1; cut < n; cut += cut < 0 ? 1 : 9) {
        for (int w = 0; w < 4; w++) {
            for (int at = 0, step = 1; at < 6000; at += step, step += at > 20 ? step : 0) {
                again(w % 2 ? "read keep" : "read nvs", cut, at + (w < 2 ? 0 : 100000));
                if (cut >= 0) {
                    g->cut_at = cut;
                    CHECK(in_child(boot_any) == 77);
                    flash_ok();
                }
                g->read_on = on[w % 2];
                g->reads = 0;
                g->read_from = at;
                g->read_to = at + (w < 2 ? 1 : 1000000);
                in_child(boot_reads);
                flash_ok();
                in_child(boot_last);
                CHECK(keep_blank());
            }
        }
    }
}

static void test_no_memory(void)
{
    full_nvs(false);
    in_child(boot_any);
    const int n = g->allocs;
    CHECK(n > 60);
    for (int at = 0; at < n; at++) {
        again("alloc", at, 0);
        g->alloc_fail = at;
        g->alloc_n = 1 + at % 3;
        in_child(boot_any);
        flash_ok();
        in_child(boot_last);
    }
}

/* The power goes during the repair, and then a firmware without nvs_keep.c runs: what is registered there is newer. */
static void old_firmware(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES) {     /* as it was: it erases */
        memset(g->nvs, 0xff, sizeof(g->nvs));
        err = nvs_flash_init();
    }
    CHECK(err == ESP_OK);
    CHECK(nvs_open("auth", NVS_READWRITE, &h) == ESP_OK);
    CHECK(nvs_set_blob(h, "rec", "new password", 12) == ESP_OK && nvs_set_u8(h, "added", 9) == ESP_OK);
    nvs_close(h);
}
static bool g_done;     /* a boot before may already have added everything, but not erased the copy */
static void boot_newer(void)
{
    nvs_keep_result_t r;
    nvs_handle_t h;
    char b[sizeof(g_blob)];
    size_t n = sizeof(b);
    uint8_t v = 0;
    CHECK(nvs_keep_init(&r) == ESP_OK && r != NVS_KEEP_READ_ONLY);
    CHECK(nvs_open("auth", NVS_READONLY, &h) == ESP_OK);
    CHECK(nvs_get_blob(h, "rec", b, &n) == ESP_OK && n == 12 && memcmp(b, "new password", 12) == 0);
    CHECK(nvs_get_u8(h, "added", &v) == ESP_OK && v == 9);
    if (g_want == NVS_KEEP_REPAIRED) {          /* there was a copy: the links are back */
        CHECK((r == NVS_KEEP_REPAIRED || g_done) && nvs_get_u8(h, "ops_open", &v) == ESP_OK && v == 1);
        nvs_close(h);
        CHECK(nvs_open("svc_spotify", NVS_READONLY, &h) == ESP_OK);
        n = sizeof(b);
        CHECK(nvs_get_str(h, "refresh", b, &n) == ESP_OK && strcmp(b, g_str) == 0);
    }
    nvs_close(h);
}
static bool would_add(void)     /* at the next boot, from the copy */
{
    nvs_handle_t h;
    uint32_t done;
    if (memcmp(g->keep + NVS_SECTORS * SECTOR + 16, "NVSKEEP1", 8) != 0) {
        return false;
    }
    if (nvs_open("nvs_keep", NVS_READONLY, &h) != ESP_OK) {
        return true;
    }
    const bool add = nvs_get_u32(h, "done", &done) != ESP_OK || memcmp(g->keep + NVS_SECTORS * SECTOR + 4, &done, 4) != 0;
    nvs_close(h);
    return add;
}
static void boot_newer_shown(void)      /* the new password, whatever fails */
{
    nvs_keep_result_t r;
    nvs_handle_t h;
    char b[sizeof(g_blob)];
    size_t n = sizeof(b);
    const esp_err_t err = nvs_keep_init(&r);
    g->read_from = g->read_to = 0;
    if (err != ESP_OK) {
        _exit(0);       /* the device restarts */
    }
    const bool broken = g->fail_to - g->fail_from > 1 && g->fail_on != 'k';
    if (broken) {       /* nvs can never be written again: what of it can still be read decides */
        esp_partition_t p = p_nvs;
        p.readonly = true;
        strcpy(p.label, "probe");
        const bool there = nvs_flash_init_partition_ptr(&p) == ESP_OK && nvs_open_from_partition("probe", "auth", NVS_READONLY, &h) == ESP_OK &&
                           nvs_get_blob(h, "rec", b, &n) == ESP_OK && n == 12;
        if (!there) {
            _exit(0);
        }
        nvs_close(h);
        nvs_flash_deinit_partition("probe");
        n = sizeof(b);
    }
    CHECK(nvs_open("auth", NVS_READONLY, &h) == ESP_OK);
    CHECK(nvs_get_blob(h, "rec", b, &n) == ESP_OK && n == 12 && memcmp(b, "new password", 12) == 0);
    nvs_close(h);
    const int from = g->fail_from, to = g->fail_to, allocs = g->alloc_n;
    g->fail_from = g->fail_to = g->alloc_n = 0;     /* it must not depend on the flash */
    CHECK(r == NVS_KEEP_READ_ONLY ? !writable() : !would_add());
    CHECK(nvs_keep_read_only() == (r == NVS_KEEP_READ_ONLY));
    g->fail_from = from;
    g->fail_to = to;
    g->alloc_n = allocs;
}
static void test_other_firmware_errors(void)
{
    static const char on[] = { 'n', 'k', 'b' };
    full_nvs(false);
    in_child(boot_any);
    const int n = g->ops;
    for (int cut = 0; cut < n; cut += 5) {
        for (int at = 0; at < 60; at += at < 12 ? 1 : 7) {
            for (int w = 0; w < 9; w++) {
                again("other firmware, then an error", cut, at * 10 + w);
                g->cut_at = cut;
                CHECK(in_child(boot_any) == 77);
                flash_ok();
                in_child(old_firmware);
                g->ops = g->allocs = g->reads = 0;
                if (w < 6) {
                    g->fail_from = at;
                    g->fail_to = w < 3 ? at + 1 : 1000000;
                    g->fail_on = on[w % 3];
                } else if (w < 8) {
                    g->alloc_fail = at;
                    g->alloc_n = w == 6 ? 2 : 40;
                } else {
                    g->read_on = 'k';
                    g->read_from = at * 12;
                    g->read_to = 1000000;
                }
                in_child(boot_newer_shown);
                in_child(boot_newer_shown);
                g_done = g->fail_on == 'k';
                flash_ok();
                g_want = memcmp(g->keep + NVS_SECTORS * SECTOR + 16, "NVSKEEP1", 8) == 0 ? NVS_KEEP_REPAIRED : NVS_KEEP_AS_IS;
                in_child(boot_newer);
                CHECK(keep_blank());
            }
        }
    }
}

static void test_other_firmware(void)
{
    full_nvs(false);
    in_child(boot_any);
    const int n = g->ops;
    int merged = 0;
    g_done = false;
    for (int cut = 0; cut < n; cut++) {
        again("other firmware", cut, 0);
        g->cut_at = cut;
        CHECK(in_child(boot_any) == 77);
        flash_ok();
        in_child(old_firmware);
        const bool marked = memcmp(g->keep + NVS_SECTORS * SECTOR + 16, "NVSKEEP1", 8) == 0;
        g_want = marked ? NVS_KEEP_REPAIRED : NVS_KEEP_AS_IS;
        merged += marked;
        g->ops = 0;
        g->cut_at = cut % 7 * 3;        /* and once more */
        if (in_child(boot_newer) == 0) {
            g_want = NVS_KEEP_AS_IS;
        }
        flash_ok();
        const bool still = memcmp(g->keep + NVS_SECTORS * SECTOR + 16, "NVSKEEP1", 8) == 0;
        g_want = still ? NVS_KEEP_REPAIRED : NVS_KEEP_AS_IS;
        in_child(boot_newer);
        CHECK(keep_blank());
    }
    CHECK(merged > 80);
}

/* The copy cannot be erased after the repair: what the user deletes then stays deleted */
static bool g_deleted;
static void boot_delete(void)
{
    nvs_keep_result_t r;
    nvs_handle_t h;
    CHECK(nvs_keep_init(&r) == ESP_OK && r == NVS_KEEP_REPAIRED && have_values());
    CHECK(nvs_open("auth", NVS_READWRITE, &h) == ESP_OK && nvs_erase_key(h, "ops_open") == ESP_OK);
    nvs_close(h);
}
static void boot_deleted(void)
{
    nvs_keep_result_t r;
    nvs_handle_t h;
    uint8_t v;
    CHECK(nvs_keep_init(&r) == ESP_OK && r == NVS_KEEP_AS_IS);
    CHECK(nvs_open("auth", NVS_READONLY, &h) == ESP_OK && nvs_get_u8(h, "ops_open", &v) == ESP_ERR_NVS_NOT_FOUND);
    nvs_close(h);
    CHECK(has_str("svc_a", "refresh", "of a"));
    CHECK(!g_deleted || (nvs_open("nvs_keep", NVS_READONLY, &h) == ESP_OK && nvs_get_u32(h, "done", &(uint32_t){ 0 }) == ESP_ERR_NVS_NOT_FOUND));
}
static void boot_deleted_reads(void)     /* reading fails for a while */
{
    nvs_keep_result_t r;
    nvs_handle_t h;
    uint8_t v;
    const esp_err_t err = nvs_keep_init(&r);
    g->read_from = g->read_to = 0;
    if (err != ESP_OK) {
        _exit(0);       /* the device restarts */
    }
    CHECK(nvs_open("auth", NVS_READONLY, &h) != ESP_OK || nvs_get_u8(h, "ops_open", &v) != ESP_OK);
}
static void test_copy_stays(void)
{
    full_nvs(false);
    in_child(boot_any);
    const int n = g->ops;
    again("copy stays", n, 0);
    g->fail_from = n - 3;       /* the mark twice, and the copy */
    g->fail_to = 1000000;
    g->fail_on = 'k';
    in_child(boot_delete);
    CHECK(memcmp(g->keep + NVS_SECTORS * SECTOR + 16, "NVSKEEP1", 8) == 0);
    in_child(boot_deleted);
    in_child(boot_deleted);
    /* also if that cannot be read for a while */
    static uint8_t nvs[sizeof(g->nvs)], keep[sizeof(g->keep)];
    memcpy(nvs, g->nvs, sizeof(nvs));
    memcpy(keep, g->keep, sizeof(keep));
    g->reads = 0;
    in_child(boot_deleted);
    const int reads = g->reads;
    CHECK(reads > 100);
    for (int from = 0; from < reads; from++) {
        for (int len = 0; len < 3; len++) {
            again("copy stays, then a read error", from, len);
            memcpy(g->nvs, nvs, sizeof(nvs));
            memcpy(g->keep, keep, sizeof(keep));
            g->fail_to = 1000000;
            g->fail_on = 'k';
            g->read_on = 'n';
            g->read_from = from;
            g->read_to = from + (len == 0 ? 1 : len == 1 ? 5 : 40);
            in_child(boot_deleted_reads);
            flash_ok();
            in_child(boot_deleted);
        }
    }
    again("copy stays", n, 1);
    memcpy(g->nvs, nvs, sizeof(nvs));
    memcpy(g->keep, keep, sizeof(keep));
    flash_ok();
    g_deleted = true;
    in_child(boot_deleted);
    CHECK(keep_blank());
    in_child(boot_deleted);
    g_deleted = false;
}

/* It can neither be erased nor marked as used, and reading fails for a while too: then nvs must not take changes */
static void boot_not_writable(void)
{
    nvs_keep_result_t r;
    const esp_err_t err = nvs_keep_init(&r);
    g->read_from = g->read_to = 0;
    if (err != ESP_OK) {
        _exit(0);       /* the device restarts */
    }
    g->fail_from = g->fail_to = 0;      /* it must not depend on the flash */
    const bool marked = memcmp(g->keep + NVS_SECTORS * SECTOR + 16, "NVSKEEP1", 8) == 0;
    CHECK(r == NVS_KEEP_READ_ONLY ? !writable() : !marked);
}
static void test_copy_stays_unmarked(void)
{
    full_nvs(false);
    in_child(boot_any);
    const int n = g->ops;
    int reads = 0;
    for (int back = 0; back <= reads && back < 1500; back += 3) {
        for (int len = 0; len < 3; len++) {
            again("copy stays, unmarked", back, len);
            g->fail_from = n - 3;
            g->fail_to = 1000000;
            g->fail_on = 'b';
            g->read_on = 'n';
            if (back > 0) {
                g->read_from = reads - back;
                g->read_to = g->read_from + (len == 0 ? 1 : len == 1 ? 30 : 200);
            }
            in_child(boot_not_writable);
            if (back == 0) {
                reads = g->reads;
            }
            flash_ok();
            in_child(boot_last);
            CHECK(keep_blank());
        }
    }
    CHECK(reads > 100);
}

/* A marked copy that is not what was written: never used over what is in nvs */
static void test_damaged_copy(void)
{
    full_nvs(false);
    in_child(boot_any);
    memcpy(g_full, g->nvs, sizeof(g_full));     /* repaired: a good nvs */
    memset(g->keep, 0xff, sizeof(g->keep));
    const uint32_t size = NVS_SECTORS * SECTOR, crc = esp_rom_crc32_le(0, g->keep, size);
    memcpy(g->keep + size, &size, 4);
    memcpy(g->keep + size + 4, &crc, 4);
    memcpy(g->keep + size + 16, "NVSKEEP1", 8);
    g->keep[100] ^= 1;
    flash_ok();
    g_want = NVS_KEEP_AS_IS;
    in_child(boot_want);
    CHECK(g->keep[100] == 0xfe);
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

/* Each test starts from its own flash, so run_host_test.sh runs them at the same time. Argument: its number; none: all */
/* ---- nvs_save.c: a save is all or nothing, now and after a restart */

/* The values of generation n: a password record, a u8 that is only there in odd ones, a link of two keys */
static char s_rec[1501], s_id[65], s_tok[580];
static const uint8_t ONE = 1;
static int gen_items(int n, nvs_keep_item_t it[4])
{
    memset(s_rec, 'a' + n % 26, sizeof(s_rec) - 1);
    memset(s_rec + 700, '\n', 3);
    memset(s_id, 'A' + n % 26, sizeof(s_id) - 1);
    memset(s_tok, '0' + n % 10, sizeof(s_tok) - 1);
    const size_t len = 900 + (size_t)(n * 97 % 600);
    it[0] = (nvs_keep_item_t){ "auth", "rec", NVS_KEEP_BLOB, s_rec, len };
    it[1] = (nvs_keep_item_t){ "auth", "ops_open", NVS_KEEP_U8, n % 2 ? &ONE : NULL, 0 };
    it[2] = (nvs_keep_item_t){ "svc_x", "client_id", NVS_KEEP_STR, s_id, 0 };
    it[3] = (nvs_keep_item_t){ "svc_x", "refresh", NVS_KEEP_STR, n % 3 ? s_tok : NULL, 0 };
    return 4;
}
static bool item_is(const nvs_keep_item_t *it)
{
    static char b[4096];
    size_t len = sizeof(b);
    const esp_err_t err = nvs_keep_get(it->ns, it->key, it->kind, b, &len);
    if (!it->value) {
        return err == ESP_ERR_NVS_NOT_FOUND;
    }
    return err == ESP_OK && (it->kind == NVS_KEEP_U8 ? b[0] == *(const char *)it->value
                             : len == (it->kind == NVS_KEEP_STR ? strlen(it->value) + 1 : it->len) && memcmp(b, it->value, len) == 0);
}
/* What was registered before and has nothing to do with the saves: it must always be there, too */
static void others_put(void)
{
    nvs_handle_t h;
    CHECK(nvs_open("other", NVS_READWRITE, &h) == ESP_OK);
    CHECK(nvs_set_blob(h, "blob", g_blob, 1100) == ESP_OK && nvs_set_str(h, "str", "abc") == ESP_OK && nvs_set_u8(h, "u8", 7) == ESP_OK);
    nvs_close(h);
}
static bool others_are(void)
{
    char b[1200];
    uint8_t v = 0;
    size_t len = sizeof(b), slen = 8;
    return nvs_keep_get("other", "blob", NVS_KEEP_BLOB, b, &len) == ESP_OK && len == 1100 && memcmp(b, g_blob, len) == 0 &&
           nvs_keep_get("other", "str", NVS_KEEP_STR, b, &slen) == ESP_OK && slen == 4 && strcmp(b, "abc") == 0 &&
           nvs_keep_get("other", "u8", NVS_KEEP_U8, &v, NULL) == ESP_OK && v == 7;
}
static bool gen_is(int n)
{
    nvs_keep_item_t it[4];
    gen_items(n, it);
    return others_are() && item_is(&it[0]) && item_is(&it[1]) && item_is(&it[2]) && item_is(&it[3]);
}
static esp_err_t gen_save(int n)
{
    nvs_keep_item_t it[4];
    return nvs_keep_save(it, gen_items(n, it));
}
static bool undo_there(void)
{
    nvs_handle_t h;
    size_t n = 0;
    const bool there = nvs_open("nvs_keep", NVS_READONLY, &h) == ESP_OK && nvs_get_str(h, "undo", NULL, &n) == ESP_OK;
    nvs_close(h);
    return there;
}

static int s_from, s_len, s_start;      /* what fails: how many operations, from which one of the save on */
static int s_again;     /* a second failure, that many operations after the first */
static bool s_still;                    /* the flash still fails at the next start */
static uint8_t s_before[8 * SECTOR];
static struct { int gen, ops; } *s_said;    /* shared: the generation that counts according to nvs_keep_save(); operations of the save */

static void save_start(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK);
    others_put();
    for (int i = 0; i <= s_start; i++) {        /* the pages are filled differently, one time also with a page to be moved */
        CHECK(gen_save(i) == ESP_OK && gen_is(i));
    }
    s_said->gen = s_start;
}
static void save_fails(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK && gen_is(s_said->gen));
    const int ops = g->ops;
    g->fail_from = ops + s_from;
    g->fail_to = ops + s_from + s_len;
    g->fail_too = s_again ? g->fail_from + s_again : 0;
    g->fail_on = 'n';
    g->cut_at = s_len ? -1 : g->fail_from;
    const int next = s_said->gen + 1;
    const esp_err_t err = gen_save(next);
    s_said->ops = g->ops - ops;
    s_said->gen += err == ESP_OK;
    CHECK(gen_is(s_said->gen));         /* what was said is so at once */
    g->cut_at = -1;
    if (s_from % 2) {                   /* works again: so does the next save, without a restart */
        g->fail_from = g->fail_to = g->fail_too = 0;
        CHECK(gen_save(next + 1) == ESP_OK && gen_is(next + 1) && !undo_there());
        s_said->gen = next + 1;
    }
}
static void save_after(void)
{
    nvs_keep_result_t r;
    if (s_still) {
        g->fail_from = g->ops;
        g->fail_to = g->ops + 100000;
        g->fail_on = 'n';
    }
    CHECK(nvs_keep_init(&r) == ESP_OK && gen_is(s_said->gen));
    g->fail_from = g->fail_to = 0;
    CHECK((r == NVS_KEEP_READ_ONLY) == nvs_keep_read_only());
    if (!s_still) {
        CHECK(!undo_there() && r == NVS_KEEP_AS_IS);
        const int ops = g->ops;
        CHECK(gen_save(s_said->gen) == ESP_OK && g->ops == ops);        /* nothing new: nothing written */
        s_said->gen++;
        CHECK(gen_save(s_said->gen) == ESP_OK && gen_is(s_said->gen));
    }
}
static void save_prepare(void)
{
    flash_ok();
    memset(g->nvs, 0xff, sizeof(g->nvs));
    memset(g->keep, 0xff, sizeof(g->keep));
    in_child(save_start);
    memcpy(s_before, g->nvs, sizeof(s_before));
}

/* The flash fails for 1, 2, 5 .. operations, from every one of a save on, and also until after the next start */
static void test_save_errors(void)
{
    static const int len[] = { 1, 2, 5, 20, 100000 };
    for (s_start = 0; s_start < 40; s_start++) {
        save_prepare();
        /* the later ones: as soon as the pages are used again, entries are moved, also those of others */
        for (size_t l = s_start < 14 ? 0 : 4; l < sizeof(len) / sizeof(len[0]); l++) {
            s_said->ops = 1 << 20;
            for (s_from = 0; s_from < s_said->ops || s_from < 40; s_from++) {
                s_len = len[l];
                snprintf(g->now, sizeof(g->now), "save %d fails from %d for %d", s_start, s_from, s_len);
                flash_ok();
                memcpy(g->nvs, s_before, sizeof(s_before));
                s_said->gen = s_start;
                in_child(save_fails);
                if (s_len > 100) {
                    s_still = true;
                    in_child(save_after);
                    s_still = false;
                }
                flash_ok();
                in_child(save_after);
                in_child(save_after);
            }
        }
    }
}

/* It fails twice in a save, at any two operations: also while the old values are put back, or when that is finished */
static void test_save_errors_twice(void)
{
    static const int start[] = { 0, 5, 14, 20 };
    s_len = 1;
    for (size_t i = 0; i < sizeof(start) / sizeof(start[0]); i++) {
        s_start = start[i];
        save_prepare();
        bool more = true;
        for (s_from = 0; more; s_from++) {
            for (s_again = 2; ; s_again++) {
                snprintf(g->now, sizeof(g->now), "save %d fails at %d and %d", s_start, s_from, s_from + s_again);
                flash_ok();
                memcpy(g->nvs, s_before, sizeof(s_before));
                s_said->gen = s_start;
                in_child(save_fails);
                more = s_from < s_said->ops;
                const bool last = s_from + s_again >= s_said->ops;
                flash_ok();
                in_child(save_after);
                if (last) {
                    break;
                }
            }
        }
        CHECK(s_from > 30);
    }
    s_again = 0;
}

/* The power goes at every operation of a save, and again while the next start puts things right: all of the old values or all of
 * the new ones */
static void save_cut(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK && gen_is(s_start));
    g->cut_at = g->ops + s_from;
    CHECK(gen_save(s_start + 1) == ESP_OK);
}
static void save_cut_boot(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK && !undo_there() && gen_is(s_start) != gen_is(s_start + 1));
}
static void save_cut_after(void)
{
    save_cut_boot();
    CHECK(gen_save(s_start + 2) == ESP_OK && gen_is(s_start + 2));
}
static void test_save_power_cut(void)
{
    static const int part[] = { 0, 7, 47 };
    for (s_start = 0; s_start < 14; s_start++) {
        save_prepare();
        bool cut = true;
        for (s_from = 0; cut; s_from++) {
            for (int p = 0; p < 3; p++) {
                snprintf(g->now, sizeof(g->now), "save %d power cut at %d %d", s_start, s_from, p);
                flash_ok();
                memcpy(g->nvs, s_before, sizeof(s_before));
                g->cut_part = part[p];
                g->cut_at = 1 << 30;
                cut = in_child(save_cut) == 77;
                if (cut && p > 0) {
                    flash_ok();
                    g->cut_part = part[p];
                    g->cut_at = s_from * p % 23;
                    in_child(save_cut_boot);
                }
                flash_ok();
                in_child(save_cut_after);
            }
        }
        CHECK(s_from > 30);
    }
}

/* Many saves with the flash failing now and then, for a write, an erase or a read, also of another task that uses NVS directly.
 * Not reads and writes at the same time until the restart: then what is saved can stay unknown (see nvs_save.c). */
static void save_many(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK && gen_is(s_said->gen) && !undo_there());
    for (int i = 0; i < 12; i++) {
        static const int len[] = { 1, 1, 2, 3, 8, 40, 200 };
        g->fail_rate = 0;
        if (rnd(4) == 0) {                          /* many times in one save */
            g->fail_from = g->fail_to = 0;
            g->fail_rate = 10 << rnd(4);
            g->fail_on = 'n';
        } else if (rnd(3) > 0) {
            g->fail_from = g->ops + (int)rnd(60);
            g->fail_to = g->fail_from + len[rnd(7)];
            g->fail_on = 'n';
        }
        if (rnd(4) == 0) {
            g->fail_from = g->fail_to = g->fail_rate = 0;
            g->read_from = g->reads + (int)rnd(500);
            g->read_to = g->read_from + len[rnd(7)];
            g->read_on = 'n';
        }
        if (rnd(3) == 0) {
            nvs_handle_t h;
            if (nvs_open("crash", NVS_READWRITE, &h) == ESP_OK) {
                nvs_set_blob(h, "r0", g_blob, 100 + rnd(400));
                nvs_close(h);
            }
        }
        const int next = s_said->gen + 1 + (int)rnd(5);
        if (gen_save(next) == ESP_OK) {
            s_said->gen = next;
        }
        g->read_from = g->read_to = 0;
        CHECK(gen_is(s_said->gen));
    }
}
static void test_save_many(void)
{
    s_start = 0;
    for (unsigned seed = 0; seed < 400; seed++) {
        save_prepare();
        s_seed = seed;
        for (int boot = 0; boot < 3; boot++) {
            snprintf(g->now, sizeof(g->now), "many saves %u %d", seed, boot);
            s_seed += 1000003u * (unsigned)boot;
            in_child(save_many);
            flash_ok();
        }
        in_child(save_after);
    }
}

/* Not enough memory, or a read that fails: it is said, and nothing changes */
static void save_no_memory(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK);
    g->alloc_fail = g->allocs + s_from;
    g->alloc_n = 1;
    const int allocs = g->allocs;
    s_said->gen += gen_save(s_start + 1) == ESP_OK;
    s_said->ops = g->allocs - allocs > s_from;
    g->alloc_fail = g->alloc_n = 0;
    CHECK(gen_is(s_said->gen));
}
static void save_read_error(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK);
    const int reads = g->reads;
    g->read_from = reads + s_from;
    g->read_to = g->read_from + s_len;
    g->read_on = 'n';
    s_said->gen += gen_save(s_start + 1) == ESP_OK;
    s_said->ops = g->reads - reads > s_from;
    g->read_from = g->read_to = 0;
    CHECK(gen_is(s_said->gen));
}
static void test_save_other_errors(void)
{
    s_start = 5;
    save_prepare();
    for (int kind = 0; kind < 4; kind++) {
        s_len = kind == 1 ? 1 : kind == 2 ? 3 : 1000;
        s_said->ops = 1;        /* the error happened */
        for (s_from = 0; s_said->ops; s_from++) {
            snprintf(g->now, sizeof(g->now), "save: other error %d from %d", kind, s_from);
            flash_ok();
            memcpy(g->nvs, s_before, sizeof(s_before));
            s_said->gen = s_start;
            in_child(kind ? save_read_error : save_no_memory);
            flash_ok();
            in_child(save_after);
        }
        CHECK(s_from > (kind ? 50 : 5));
    }
}

/* A write fails, and from then on nothing can be read: whether "undo" is gone is not known. What was said is still so when it
 * works again. And a save after another task's failure needs no second try. */
static void save_blind(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK);
    const int ops = g->ops;
    g->fail_from = ops + s_from;
    g->fail_to = 1 << 30;
    g->fail_on = 'n';
    g->then_blind = true;
    s_said->gen += gen_save(s_start + 1) == ESP_OK;
    s_said->ops = g->ops - ops > s_from;
    flash_ok();
    CHECK(gen_is(s_said->gen) && !undo_there());
}
static void save_after_others(void)
{
    nvs_keep_result_t r;
    nvs_handle_t h;
    CHECK(nvs_keep_init(&r) == ESP_OK && nvs_open("crash", NVS_READWRITE, &h) == ESP_OK);
    g->fail_from = g->ops + s_from;
    g->fail_to = g->fail_from + 1;
    g->fail_on = 'n';
    s_said->ops = nvs_set_blob(h, "r0", g_blob, 400) != ESP_OK;
    nvs_close(h);
    g->fail_from = g->fail_to = 0;
    if (s_said->ops) {      /* until NVS is opened again the library cannot write: neither entries nor their state */
        const int ops = g->ops;
        CHECK(nvs_open("other", NVS_READWRITE, &h) != ESP_OK || nvs_set_u8(h, "u8", 8) != ESP_OK);
        CHECK(g->ops == ops);
    }
    const uint8_t one = 1;
    const nvs_keep_item_t safe = { "script", "safe", NVS_KEEP_U8, &one, 0 };
    if (s_from % 2) {       /* but what is wanted in any case is saved, too */
        CHECK(nvs_keep_put(&safe, 0) == ESP_OK && item_is(&safe));
    }
    CHECK(gen_save(s_start + 1) == ESP_OK && gen_is(s_start + 1));
    CHECK(s_from % 2 == 0 || item_is(&safe));
    s_said->gen = s_start + 1;
}
/* Clearing it failed and could not be put back yet: then it is set again, and that counts */
static void put_after_refused(void)
{
    nvs_keep_result_t r;
    const uint8_t one = 1, zero = 0;
    nvs_keep_item_t safe = { "script", "safe", NVS_KEEP_U8, &zero, 0 };
    CHECK(nvs_keep_init(&r) == ESP_OK);
    g->fail_from = g->ops + s_from;
    g->fail_to = 1 << 30;
    g->fail_on = 'n';
    s_said->ops = nvs_keep_save(&safe, 1) != ESP_OK;
    CHECK(others_are() && gen_is(s_start) && nvs_keep_read_only() == (s_said->ops && s_from > 0));
    g->fail_from = g->fail_to = 0;
    safe.value = &one;
    CHECK(nvs_keep_put(&safe, 0) == ESP_OK && item_is(&safe));
    CHECK(gen_save(s_start + 1) == ESP_OK && gen_is(s_start + 1) && item_is(&safe) && !nvs_keep_read_only());
    s_said->gen = s_start + 1;
}
/* The same, but what was refused is something else: setting the mark does not make it count */
static void put_while_refused(void)
{
    nvs_keep_result_t r;
    const uint8_t one = 1;
    const nvs_keep_item_t safe = { "script", "safe", NVS_KEEP_U8, &one, 0 }, x = { "script", "x", NVS_KEEP_U8, &one, 0 };
    CHECK(nvs_keep_init(&r) == ESP_OK);
    g->fail_from = g->ops + s_from;
    g->fail_to = 1 << 30;
    g->fail_on = 'n';
    s_said->ops = gen_save(s_start + 1) != ESP_OK;
    s_said->gen = s_start + !s_said->ops;
    g->fail_from = g->fail_to = 0;
    CHECK(nvs_keep_put(&safe, 0) == ESP_OK && item_is(&safe) && gen_is(s_said->gen));
    CHECK(nvs_keep_save(&x, 1) == ESP_OK && item_is(&x) && item_is(&safe) && gen_is(s_said->gen) && !undo_there());
}
static void test_save_blind(void)
{
    s_start = 5;
    save_prepare();
    for (int kind = 0; kind < 4; kind++) {
        s_said->ops = 1;
        for (s_from = 0; s_said->ops; s_from++) {
            snprintf(g->now, sizeof(g->now), "save: blind, after others, put: %d %d", kind, s_from);
            flash_ok();
            memcpy(g->nvs, s_before, sizeof(s_before));
            s_said->gen = s_start;
            in_child(kind == 0 ? save_blind : kind == 1 ? save_after_others : kind == 2 ? put_after_refused : put_while_refused);
            flash_ok();
            in_child(save_after);
        }
        CHECK(s_from > (kind ? 5 : 30));
    }
}

/* Only the token of a link is saved, again and again, until other entries are moved to make room. The flash fails for good within
 * that, also at the next start: what is in two pages then is not taken for damaged */
static esp_err_t token_save(int n)
{
    nvs_keep_item_t it[4];
    gen_items(n * 3 + 1, it);
    return nvs_keep_save(&it[3], 1);
}
static bool token_is(int n)
{
    nvs_keep_item_t it[4];
    gen_items(n * 3 + 1, it);
    const bool is = item_is(&it[3]);
    gen_items(1, it);
    return is && others_are() && item_is(&it[0]) && item_is(&it[1]) && item_is(&it[2]);
}
static void token_next(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK && token_is(s_start));
    const int ops = g->ops;
    if (s_from >= 0) {
        g->fail_from = ops + s_from;
        g->fail_to = 1 << 30;
        g->fail_on = 'n';
    }
    s_said->gen = s_start + (token_save(s_start + 1) == ESP_OK);
    s_said->ops = g->ops - ops;
    CHECK(token_is(s_said->gen));
}
static void token_after(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK && token_is(s_said->gen));
}
/* It works again and then fails for good in the next save, so that NVS is only read */
static void token_part_erased(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK && token_is(s_said->gen));
    g->fail_from = g->ops + s_len;
    g->fail_to = 1 << 30;
    g->fail_on = 'n';
    s_said->gen += token_save(s_said->gen + 1) == ESP_OK;
    CHECK(token_is(s_said->gen));
}
/* Entries that stay get into every page: otherwise there is always an empty one, and nothing is moved */
static void spread(void)
{
    nvs_handle_t h;
    const char key[] = { 'f', (char)('0' + s_start % 9), 0 };
    CHECK(nvs_flash_init() == ESP_OK && nvs_open("spread", NVS_READWRITE, &h) == ESP_OK);
    CHECK(nvs_set_blob(h, key, g_blob, 900 + (size_t)s_start) == ESP_OK);
    nvs_close(h);
}
static void test_save_moves(void)
{
    s_start = 1;
    save_prepare();
    int moves = 0;
    bool part_erased = false;
    for (s_start = 0; s_start < 60; s_start++) {
        snprintf(g->now, sizeof(g->now), "token %d", s_start);
        s_from = -1;
        flash_ok();
        in_child(spread);
        memcpy(s_before, g->nvs, sizeof(s_before));
        in_child(token_next);
        static uint8_t next[sizeof(s_before)];
        memcpy(next, g->nvs, sizeof(next));
        const int n = s_said->ops;
        moves += n > 50;
        for (s_from = 0; n > 50 && s_from < n; s_from++) {
            snprintf(g->now, sizeof(g->now), "token %d fails from %d", s_start, s_from);
            flash_ok();
            memcpy(g->nvs, s_before, sizeof(s_before));
            in_child(token_next);
            if (g->erase_failed) {      /* everything is moved; a part of the bits of the old page is erased, but not its state */
                static uint8_t image[sizeof(s_before)];
                for (int pg = 0; pg < NVS_SECTORS; pg++) {
                    uint8_t *h = g->nvs + pg * SECTOR;
                    for (int i = 4; memcmp(h, "\xf8\xff\xff\xff", 4) == 0 && i < 32; i++) {
                        h[i] |= 0x5a;
                        part_erased = true;
                    }
                }
                memcpy(image, g->nvs, sizeof(image));
                const int gen = s_said->gen;
                for (s_len = 0; s_len < 24; s_len++) {
                    flash_ok();
                    memcpy(g->nvs, image, sizeof(image));
                    s_said->gen = gen;
                    in_child(token_part_erased);
                    flash_ok();
                    g->fail_to = 1 << 30;
                    g->fail_on = 'n';
                    in_child(token_after);
                }
            }
            flash_ok();
            g->fail_to = 1 << 30;
            g->fail_on = 'n';
            in_child(token_after);
            flash_ok();
            in_child(token_after);
        }
        memcpy(s_before, next, sizeof(s_before));
        memcpy(g->nvs, next, sizeof(next));
    }
    CHECK(moves > 5 && part_erased);
}

/* A read fails at the start, after a save or after one that was interrupted: nothing is taken for left over and removed, and the
 * right values are used, or the device starts again */
static void boot_read_error(void)
{
    nvs_keep_result_t r;
    g->read_from = s_from;
    g->read_to = s_from + s_len;
    g->read_on = 'n';
    const esp_err_t err = nvs_keep_init(&r);
    s_said->ops = g->reads > s_from;
    g->read_from = g->read_to = 0;
    CHECK(err != ESP_OK || gen_is(s_start));
    /* nothing can be read: that is not "nothing is registered" */
    CHECK(err != ESP_OK || r == NVS_KEEP_READ_ONLY || s_len < 100 || !s_said->ops);
}
static void test_save_boot_read_errors(void)
{
    static const int len[] = { 1, 3, 1 << 20 };
    static uint8_t cut[sizeof(s_before)];
    for (s_start = 0; s_start < 14; s_start++) {
        save_prepare();
        for (int kind = 0; kind < 6; kind++) {
            memcpy(cut, s_before, sizeof(cut));
            if (kind >= 3) {
                flash_ok();
                memcpy(g->nvs, s_before, sizeof(s_before));
                g->cut_at = 1 << 30;
                s_from = 25;        /* after "undo", and before it is removed again */
                CHECK(in_child(save_cut) == 77);
                memcpy(cut, g->nvs, sizeof(cut));
            }
            s_len = len[kind % 3];
            s_said->ops = 1;
            for (s_from = 0; s_said->ops; s_from++) {
                snprintf(g->now, sizeof(g->now), "boot %d %d: read error at %d", s_start, kind, s_from);
                flash_ok();
                memcpy(g->nvs, cut, sizeof(cut));
                s_said->gen = s_start;
                in_child(boot_read_error);
                flash_ok();
                in_child(save_after);
            }
        }
    }
}

/* The power goes in a save, then another firmware runs, which knows nothing of nvs_keep_save(), and the user registers something
 * there: that counts, and the rest is as it was before the save */
static void other_registers(void)
{
    nvs_handle_t h;
    CHECK(nvs_flash_init() == ESP_OK && nvs_open("svc_x", NVS_READWRITE, &h) == ESP_OK);
    CHECK(nvs_set_str(h, "client_id", "other") == ESP_OK);
    nvs_close(h);
}
static void other_kept(void)
{
    nvs_keep_result_t r;
    nvs_keep_item_t it[4];
    CHECK(nvs_keep_init(&r) == ESP_OK && !undo_there());
    CHECK(has_str("svc_x", "client_id", "other"));
    gen_items(s_start, it);
    const bool old = item_is(&it[0]) && item_is(&it[1]) && item_is(&it[3]);
    gen_items(s_start + 1, it);
    CHECK(old != (item_is(&it[0]) && item_is(&it[1]) && item_is(&it[3])));
    s_said->gen += old;
}
static void test_save_other_firmware(void)
{
    s_start = 4;
    save_prepare();
    s_said->gen = 0;
    int code = 77;
    for (s_from = 0; code == 77; s_from++) {
        snprintf(g->now, sizeof(g->now), "save: other firmware %d", s_from);
        flash_ok();
        memcpy(g->nvs, s_before, sizeof(s_before));
        g->cut_at = 1 << 30;
        code = in_child(save_cut);
        flash_ok();
        in_child(other_registers);
        in_child(other_kept);
    }
    CHECK(s_said->gen > 20);
}

/* What cannot be saved is refused before anything is written; a damaged value can be replaced */
static void save_refused(void)
{
    nvs_keep_result_t r;
    static char big[4001];
    memset(big, 'x', sizeof(big) - 1);
    CHECK(nvs_keep_init(&r) == ESP_OK);
    nvs_handle_t h, other;
    CHECK(nvs_open("t", NVS_READWRITE, &h) == ESP_OK && nvs_open("other", NVS_READWRITE, &other) == ESP_OK);
    CHECK(nvs_set_blob(h, "zero", "a\0b", 3) == ESP_OK && nvs_set_blob(h, "big", big, 4000) == ESP_OK && nvs_set_u8(h, "u", 1) == ESP_OK);
    int ops = g->ops;
    nvs_keep_item_t it[] = { { "t", "zero", NVS_KEEP_BLOB, "a\0c", 3 }, { "t", "u", NVS_KEEP_U8, NULL, 0 } };
    CHECK(nvs_keep_save(it, 2) == ESP_ERR_INVALID_ARG);
    it[0].value = big;
    it[0].len = 3872;
    CHECK(nvs_keep_save(it, 2) == ESP_ERR_INVALID_SIZE && g->ops == ops);
    char b[8];
    size_t len = sizeof(b);
    uint8_t v = 0;
    CHECK(nvs_keep_get("t", "zero", NVS_KEEP_BLOB, b, &len) == ESP_OK && len == 3 && memcmp(b, "a\0b", 3) == 0);
    len = 2;
    CHECK(nvs_keep_get("t", "zero", NVS_KEEP_BLOB, b, &len) == ESP_ERR_NVS_INVALID_LENGTH && len == 3);
    len = sizeof(b);
    CHECK(nvs_keep_get("t", "none", NVS_KEEP_STR, b, &len) == ESP_ERR_NVS_NOT_FOUND);
    CHECK(nvs_keep_get("none", "none", NVS_KEEP_STR, b, &len) == ESP_ERR_NVS_NOT_FOUND);
    it[0].value = "new";
    it[0].len = 3;
    for (int i = 0; i < 2; i++) {
        it[0].key = i ? "big" : "zero";
        bool failed = true;
        for (int from = 0; failed && from < 200; from++) {      /* it fails: the other one of the two is as before */
            const nvs_keep_item_t old[] = { { "t", it[0].key, NVS_KEEP_BLOB, NULL, 0 }, { "t", "u", NVS_KEEP_U8, &(const uint8_t){ 1 }, 0 } };
            CHECK(nvs_keep_save(old, 2) == ESP_OK && nvs_open("t", NVS_READWRITE, &h) == ESP_OK);
            CHECK(nvs_set_blob(h, it[0].key, i ? big : "a\0b", i ? 4000 : 3) == ESP_OK);
            g->fail_from = g->ops + from;
            g->fail_to = g->fail_from + 1;
            g->fail_on = 'n';
            failed = nvs_keep_save(it, 2) != ESP_OK;
            g->fail_from = g->fail_to = 0;
            const esp_err_t err = nvs_keep_get("t", "u", NVS_KEEP_U8, &v, NULL);
            CHECK(failed ? err == ESP_OK && v == 1 : err == ESP_ERR_NVS_NOT_FOUND);
        }
        len = sizeof(b);
        CHECK(!failed && nvs_keep_get("t", it[0].key, NVS_KEEP_BLOB, b, &len) == ESP_OK && len == 3 && memcmp(b, "new", 3) == 0);
    }
    /* good ones that were saved one by one are too much together: refused, and both stay */
    nvs_keep_item_t two[] = { { "t", "p", NVS_KEEP_STR, big, 0 }, { "t", "q", NVS_KEEP_STR, big, 0 } };
    big[2500] = 0;
    CHECK(nvs_keep_save(&two[0], 1) == ESP_OK && nvs_keep_save(&two[1], 1) == ESP_OK);
    two[0].value = two[1].value = "y";
    ops = g->ops;
    CHECK(nvs_keep_save(two, 2) == ESP_ERR_INVALID_SIZE && g->ops == ops);
    static char got[3000];
    for (int i = 0; i < 2; i++) {
        len = sizeof(got);
        CHECK(nvs_keep_get("t", two[i].key, NVS_KEEP_STR, got, &len) == ESP_OK && len == 2501);
        two[i].value = NULL;
        CHECK(nvs_keep_save(&two[i], 1) == ESP_OK);
    }
    /* a normal save does not disturb who has NVS open */
    CHECK(nvs_open("other", NVS_READWRITE, &other) == ESP_OK && gen_save(1) == ESP_OK && nvs_set_u8(other, "x", 1) == ESP_OK);
}
static void save_read_only(void)
{
    nvs_keep_result_t r;
    CHECK(nvs_keep_init(&r) == ESP_OK && r == NVS_KEEP_READ_ONLY);
    nvs_handle_t h;
    CHECK(nvs_open("auth", NVS_READONLY, &h) == ESP_OK);
    const int ops = g->ops;
    CHECK(gen_save(1) == ESP_ERR_NVS_READ_ONLY && g->ops == ops && nvs_keep_read_only());
    uint8_t v = 0;
    CHECK(nvs_get_u8(h, "ops_open", &v) == ESP_OK && v == 1);     /* not opened again for nothing */
    v = 0;
    CHECK(nvs_keep_get("auth", "ops_open", NVS_KEEP_U8, &v, NULL) == ESP_OK && v == 1);
}
static void test_save_refused(void)
{
    s_start = 0;
    save_prepare();
    in_child(save_refused);
    full_nvs(false);
    p_keep.size = SECTOR;       /* too small to repair nvs */
    in_child(save_read_only);
    p_keep.size = sizeof(g->keep);
}

int main(int argc, char **argv)
{
    static void (*const tests[])(void) = {
        test_normal, test_repair, test_power_cut, test_errors, test_put_back, test_wrong_writes, test_read_errors, test_no_memory,
        test_other_firmware, test_other_firmware_errors, test_damaged_copy, test_read_only, test_newer_version,
        test_partly_erased, test_copy_stays, test_copy_stays_unmarked, test_save_errors, test_save_power_cut,
        test_save_many, test_save_other_errors, test_save_other_firmware, test_save_refused, test_save_blind,
        test_save_boot_read_errors, test_save_moves, test_save_errors_twice,
    };
    const int n = sizeof(tests) / sizeof(tests[0]), only = argc > 1 ? atoi(argv[1]) : -1;
    if (only >= n) {
        return 2;       /* no such test */
    }
    g = mmap(NULL, sizeof(*g), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (g == MAP_FAILED) {
        return 1;
    }
    s_said = mmap(NULL, sizeof(*s_said), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (s_said == MAP_FAILED) {
        return 1;
    }
    values_init();
    for (int i = 0; i < n; i++) {
        if (only < 0 || only == i) {
            tests[i]();
        }
    }
    printf("test_nvs_keep %s: %d checks, %d failed\n", only < 0 ? "(all)" : argv[1], g->checks, g->failed);
    return g->failed != 0;
}
