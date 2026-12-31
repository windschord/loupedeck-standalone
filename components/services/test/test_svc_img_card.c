/* Host tests for components/services/svc_img_card.c: the pictures that are kept on the SD card (REQ-0059). The cipher is a stand-in: the
 * real one is that of the platform. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "storage.h"
#include "svc_img_card.h"

static int g_checks, g_fail, g_locked;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint64_t s_free = 1ULL << 30;
void storage_lock(void) { g_locked++; }
void storage_unlock(void) { g_locked--; }
uint64_t storage_free_bytes(void) { return s_free; }

static void tag_of(const uint8_t *key, const uint8_t *iv, const uint8_t *aad, size_t al, const uint8_t *ct, size_t n, uint8_t tag[16])
{
    uint64_t h = 1469598103934665603ULL;
    const struct { const uint8_t *p; size_t n; } part[] = { { key, 32 }, { iv, 12 }, { aad, al }, { ct, n } };
    for (int k = 0; k < 4; k++) {
        for (size_t i = 0; i < part[k].n; i++) {
            h = (h ^ part[k].p[i]) * 1099511628211ULL;
        }
    }
    memcpy(tag, &h, 8);
    memcpy(tag + 8, &h, 8);
}

bool svc_card_seal(const uint8_t key[32], const uint8_t iv[12], const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t n, uint8_t *out)
{
    CHECK(g_locked == 0, "the card is not held while the picture is sealed");
    for (size_t i = 0; i < n; i++) {
        out[i] = in[i] ^ key[i % 32] ^ iv[i % 12];
    }
    tag_of(key, iv, aad, aad_len, out, n, out + n);
    return true;
}

bool svc_card_unseal(const uint8_t key[32], const uint8_t iv[12], const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t n, uint8_t *out)
{
    uint8_t tag[16];
    tag_of(key, iv, aad, aad_len, in, n, tag);
    if (memcmp(tag, in + n, 16)) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        out[i] = in[i] ^ key[i % 32] ^ iv[i % 12];
    }
    return true;
}

bool svc_card_random(uint8_t *out, size_t n)
{
    static uint8_t next = 1;
    for (size_t i = 0; i < n; i++) {
        out[i] = next++;
    }
    return true;
}

#define T0 1798700000u   /* a day in 2026 */
#define PATH "covers.bin"
static svc_card_slot_t s[SVC_CARD_SLOTS];

static void test_choose(void)
{
    memset(s, 0, sizeof(s));
    CHECK(svc_card_find(s, SVC_CARD_SLOTS, 0, T0) == -1 && svc_card_find(s, SVC_CARD_SLOTS, 5, T0) == -1, "nothing there");
    CHECK(svc_card_victim(s, SVC_CARD_SLOTS) == 0, "a free place");
    for (int i = 0; i < SVC_CARD_SLOTS; i++) {
        s[i] = (svc_card_slot_t){ 100 + (uint64_t)i, T0 + (uint32_t)((i + 7) % SVC_CARD_SLOTS) };
    }
    CHECK(svc_card_find(s, SVC_CARD_SLOTS, 103, T0 + 600) == 3, "found");
    CHECK(svc_card_victim(s, SVC_CARD_SLOTS) == SVC_CARD_SLOTS - 7, "the oldest makes room");
    s[9].key = 0;
    CHECK(svc_card_victim(s, SVC_CARD_SLOTS) == 9, "a free one first");
    const svc_card_slot_t c = { 1, T0 };
    CHECK(!svc_card_expired(&c, T0) && !svc_card_expired(&c, T0 + SVC_CARD_KEEP_S - 1) && svc_card_expired(&c, T0 + SVC_CARD_KEEP_S), "30 days");
    CHECK(svc_card_expired(&c, T0 - 1), "from the future: the clock was wrong");
    CHECK(!svc_card_expired(&c, 0) && !svc_card_expired(&c, SVC_CARD_CLOCK_SET - 1), "nobody knows before the clock is set");
    CHECK(svc_card_find(&c, 1, 1, T0 + SVC_CARD_KEEP_S) == -1 && svc_card_find(&c, 1, 1, 0) == 0, "an expired one is not used");
}

static void test_file(void)
{
    static uint8_t a[SVC_CARD_PIX_BYTES], b[SVC_CARD_PIX_BYTES], got[SVC_CARD_PIX_BYTES];
    svc_card_secret_t k, other;
    for (size_t i = 0; i < sizeof(a); i++) {
        a[i] = (uint8_t)(i * 7);
        b[i] = (uint8_t)(i * 13 + 1);
    }
    svc_card_random((uint8_t *)&k, sizeof(k));
    svc_card_random((uint8_t *)&other, sizeof(other));
    unlink(PATH);
    CHECK(svc_card_scan(PATH, &k, s) == SVC_CARD_NONE && svc_card_read(PATH, &k, 0, 1, got) == SVC_CARD_NONE &&
          svc_card_write(PATH, &k, 0, 1, T0, a) == SVC_CARD_NONE && svc_card_wipe(PATH, 0) == SVC_CARD_NONE, "no file");
    CHECK(access(PATH, F_OK) != 0, "and none is made by the way");
    s_free = 70 << 20;
    CHECK(svc_card_create(PATH) == SVC_CARD_FAILED && access(PATH, F_OK) != 0, "room for the settings stays free");
    s_free = 1ULL << 30;
    CHECK(svc_card_create(PATH) == SVC_CARD_OK, "created");
    struct stat st;
    const off_t size = (off_t)SVC_CARD_SLOTS * SVC_CARD_SLOT_BYTES;
    CHECK(stat(PATH, &st) == 0 && st.st_size == size, "all of it is allocated at once");
    CHECK(svc_card_scan(PATH, &k, s) == SVC_CARD_OK && svc_card_victim(s, SVC_CARD_SLOTS) == 0, "empty");

    CHECK(svc_card_write(PATH, &k, 0, 11, T0, a) == SVC_CARD_OK && svc_card_write(PATH, &k, SVC_CARD_SLOTS - 1, 22, T0 + 5, b) == SVC_CARD_OK, "written");
    CHECK(stat(PATH, &st) == 0 && st.st_size == size, "the file does not grow");
    CHECK(svc_card_scan(PATH, &k, s) == SVC_CARD_OK && s[0].key == 11 && s[0].at == T0 && s[SVC_CARD_SLOTS - 1].key == 22 &&
          s[SVC_CARD_SLOTS - 1].at == T0 + 5 && s[1].key == 0, "known after a restart");
    CHECK(svc_card_read(PATH, &k, 0, 11, got) == SVC_CARD_OK && !memcmp(got, a, sizeof(a)), "read");
    CHECK(svc_card_read(PATH, &k, SVC_CARD_SLOTS - 1, 22, got) == SVC_CARD_OK && !memcmp(got, b, sizeof(b)), "the last place, too");
    CHECK(svc_card_write(PATH, &k, 1, 33, T0, b) == SVC_CARD_OK && svc_card_read(PATH, &k, 0, 11, got) == SVC_CARD_OK &&
          svc_card_wipe(PATH, 1) == SVC_CARD_OK && svc_card_read(PATH, &k, 0, 11, got) == SVC_CARD_OK, "the next place is another one");
    CHECK(svc_card_read(PATH, &k, 0, 22, got) == SVC_CARD_NONE, "another picture is there now");
    CHECK(svc_card_scan(PATH, &other, s) == SVC_CARD_OK && s[0].key == 0 && svc_card_read(PATH, &other, 0, 11, got) == SVC_CARD_NONE,
          "what another key wrote does not count");

    FILE *f = fopen(PATH, "r+b");   /* the power failed while place 0 was written: the start is new, the rest is not */
    CHECK(f && fseek(f, 9000, SEEK_SET) == 0 && fwrite(b, 1, 512, f) == 512 && fclose(f) == 0, "torn");
    CHECK(svc_card_scan(PATH, &k, s) == SVC_CARD_OK && s[0].key == 11 && svc_card_read(PATH, &k, 0, 11, got) == SVC_CARD_NONE, "is not shown");
    f = fopen(PATH, "rb");
    static uint8_t raw[SVC_CARD_SLOT_BYTES];
    CHECK(f && fseek(f, (long)(size - SVC_CARD_SLOT_BYTES), SEEK_SET) == 0 && fread(raw, 1, sizeof(raw), f) == sizeof(raw) && fclose(f) == 0, "raw");
    CHECK(memcmp(raw + 40, b, 64), "not in the clear");

    CHECK(svc_card_wipe(PATH, SVC_CARD_SLOTS - 1) == SVC_CARD_OK && svc_card_read(PATH, &k, SVC_CARD_SLOTS - 1, 22, got) == SVC_CARD_NONE &&
          svc_card_scan(PATH, &k, s) == SVC_CARD_OK && s[SVC_CARD_SLOTS - 1].key == 0, "wiped");
    CHECK(truncate(PATH, SVC_CARD_SLOT_BYTES * 3) == 0 && svc_card_scan(PATH, &k, s) == SVC_CARD_NONE && s[0].key == 0, "a cut file is made anew");
    CHECK(truncate(PATH, 0) == 0 && svc_card_scan(PATH, &k, s) == SVC_CARD_NONE, "an empty one, too");
    svc_card_delete(PATH);
    CHECK(access(PATH, F_OK) != 0, "deleted");
    svc_card_delete(PATH);
    CHECK(g_locked == 0, "the lock is given back");
}

int main(void)
{
    test_choose();
    test_file();
    printf("svc_img_card: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail != 0;
}
