/* Host tests for components/services/svc_img_core.c (decode scale choice, fitting, cache key and LRU bookkeeping). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "svc_img_core.h"

static int g_fail, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void test_url(void)
{
    CHECK(svc_img_url_ok("https://i.scdn.co/image/ab67616d00001e02aaaaaaaaaaaaaaaaaaaaaaaa"), "normal url");
    CHECK(!svc_img_url_ok(NULL), "null");
    CHECK(!svc_img_url_ok(""), "empty");
    CHECK(!svc_img_url_ok("http://i.scdn.co/x"), "plain http refused");
    CHECK(!svc_img_url_ok("https://"), "no host");
    CHECK(!svc_img_url_ok("https://a b"), "blank");
    CHECK(!svc_img_url_ok("https://a\"b"), "quote");
    CHECK(!svc_img_url_ok("https://a\\b"), "backslash");
    CHECK(!svc_img_url_ok("https://a\nb"), "newline");
    CHECK(!svc_img_url_ok("https://a\x7f"), "DEL");
    CHECK(!svc_img_url_ok("https://\xc3\xa9"), "non ascii");
    char longu[SVC_IMG_URL_MAX + 8];
    memset(longu, 'a', sizeof(longu));
    memcpy(longu, "https://", 8);
    longu[SVC_IMG_URL_MAX] = 0;
    CHECK(!svc_img_url_ok(longu), "length SVC_IMG_URL_MAX refused");
    longu[SVC_IMG_URL_MAX - 1] = 0;
    CHECK(svc_img_url_ok(longu), "just below the limit");
}

static void test_scale(void)
{
    CHECK(svc_img_pick_scale(640, 640, 90) == 2, "640 -> 1/4 = 160");
    CHECK(svc_img_pick_scale(300, 300, 90) == 1, "300 -> 1/2 = 150");
    CHECK(svc_img_pick_scale(64, 64, 90) == 0, "smaller than the target: no reduction");
    CHECK(svc_img_pick_scale(90, 90, 90) == 0, "equal");
    CHECK(svc_img_pick_scale(180, 180, 90) == 1, "exactly 2x");
    CHECK(svc_img_pick_scale(4000, 4000, 90) == 3, "never beyond 1/8");
    CHECK(svc_img_pick_scale(640, 100, 90) == 0, "short side limits the reduction");
}

static void test_fit(void)
{
    uint16_t dst[90 * 90];
    CHECK(!svc_img_fit_rgb565(NULL, 4, 4, dst, 2, 2), "null src");
    uint16_t px[16] = { 0 };
    CHECK(!svc_img_fit_rgb565(px, 4, 4, NULL, 2, 2), "null dst");
    CHECK(!svc_img_fit_rgb565(px, 0, 4, dst, 2, 2), "zero width");
    CHECK(!svc_img_fit_rgb565(px, 4, 4, dst, 0, 2), "zero target");
    CHECK(!svc_img_fit_rgb565(px, 5000, 4, dst, 2, 2), "absurd width");

    /* uniform colour survives any scaling unchanged */
    uint16_t *big = malloc(300 * 300 * sizeof(*big));
    for (int i = 0; i < 300 * 300; i++) {
        big[i] = 0xF81F;
    }
    CHECK(svc_img_fit_rgb565(big, 300, 300, dst, 90, 90), "300 -> 90");
    int bad = 0;
    for (int i = 0; i < 90 * 90; i++) {
        bad += dst[i] != 0xF81F;
    }
    CHECK(bad == 0, "uniform stays uniform (%d bad)", bad);

    /* 2x2 averaging: 4 pixels red / 0 / red / 0 -> half red (rounded) */
    uint16_t quad[4] = { 0xF800, 0x0000, 0xF800, 0x0000 };
    uint16_t one;
    CHECK(svc_img_fit_rgb565(quad, 2, 2, &one, 1, 1), "2x2 -> 1x1");
    CHECK(((one >> 11) & 0x1f) == 16 && (one & 0x7ff) == 0, "average red = 16 (got 0x%04x)", one);

    /* enlarge = nearest: 2x2 -> 4x4 */
    uint16_t src2[4] = { 0x1111, 0x2222, 0x3333, 0x4444 };
    uint16_t up[16];
    CHECK(svc_img_fit_rgb565(src2, 2, 2, up, 4, 4), "2x2 -> 4x4");
    CHECK(up[0] == 0x1111 && up[1] == 0x1111 && up[2] == 0x2222 && up[3] == 0x2222 && up[12] == 0x3333 && up[15] == 0x4444, "nearest enlarge");

    /* wide source: centre crop. 8x2 -> 2x2, columns 3..4 of the source are the centre (width 2) */
    uint16_t wide[16];
    for (int y = 0; y < 2; y++) {
        for (int x = 0; x < 8; x++) {
            wide[y * 8 + x] = (uint16_t)(x + 1) << 11;   /* red = column + 1 */
        }
    }
    uint16_t w2[4];
    CHECK(svc_img_fit_rgb565(wide, 8, 2, w2, 2, 2), "wide crop");
    CHECK(((w2[0] >> 11) & 0x1f) == 4 && ((w2[1] >> 11) & 0x1f) == 5, "centre columns kept (%d %d)", (w2[0] >> 11) & 0x1f, (w2[1] >> 11) & 0x1f);

    /* tall source: 2x8 -> 2x2, rows 3..4 */
    uint16_t tall[16];
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 2; x++) {
            tall[y * 2 + x] = (uint16_t)(y + 1) << 11;
        }
    }
    CHECK(svc_img_fit_rgb565(tall, 2, 8, w2, 2, 2), "tall crop");
    CHECK(((w2[0] >> 11) & 0x1f) == 4 && ((w2[2] >> 11) & 0x1f) == 5, "centre rows kept");

    /* degenerate: 1 x 100 strip into 1x1 / 90x90 must not read out of bounds (ASan) */
    uint16_t strip[100];
    memset(strip, 0x55, sizeof(strip));
    CHECK(svc_img_fit_rgb565(strip, 1, 100, dst, 90, 90), "strip -> key");
    CHECK(svc_img_fit_rgb565(strip, 100, 1, dst, 90, 90), "strip (wide) -> key");
    CHECK(svc_img_fit_rgb565(strip, 1, 100, dst, 1, 1), "strip -> 1x1");
    free(big);
}

static void test_cache(void)
{
    uint64_t a = svc_img_key("https://i.scdn.co/image/a"), b = svc_img_key("https://i.scdn.co/image/b");
    CHECK(a != b && a != 0 && b != 0, "distinct non-zero keys");
    CHECK(a == svc_img_key("https://i.scdn.co/image/a"), "stable");
    CHECK(svc_img_key(NULL) != 0 && svc_img_key("") != 0, "never 0");

    svc_imgc_slot_t s[3];
    memset(s, 0, sizeof(s));
    CHECK(svc_imgc_victim(s, 3) == 0, "first empty slot");
    s[0] = (svc_imgc_slot_t){ a, 5 };
    CHECK(svc_imgc_victim(s, 3) == 1, "next empty slot");
    s[1] = (svc_imgc_slot_t){ b, 3 };
    s[2] = (svc_imgc_slot_t){ 99, 9 };
    CHECK(svc_imgc_victim(s, 3) == 1, "least recently used (3)");
    CHECK(svc_imgc_find(s, 3, a) == 0 && svc_imgc_find(s, 3, b) == 1 && svc_imgc_find(s, 3, 12345) == -1, "find");
    CHECK(svc_imgc_find(s, 3, 0) == -1, "key 0 never matches an empty slot");
    CHECK(svc_imgc_find(NULL, 3, a) == -1, "null table");
    CHECK(svc_imgc_victim(NULL, 3) == -1 && svc_imgc_victim(s, 0) == -1, "bad args");
    /* clock wrap: used = 0xFFFFFFFF is older than used = 2 */
    s[0].used = 2;
    s[1].used = 0xFFFFFFFFu;
    s[2].used = 3;
    CHECK(svc_imgc_victim(s, 3) == 1, "wrap-safe ordering");
}

/* REQ-0050 */
static void test_round(void)
{
    uint16_t p[48 * 48];
    for (int i = 0; i < 48 * 48; i++) {
        p[i] = 0xFFFF;
    }
    svc_img_round_rgb565(p, 48, 48, 4, 0x0000);
    CHECK(p[0] == 0 && p[47] == 0 && p[47 * 48] == 0 && p[47 * 48 + 47] == 0, "corners take the background");
    CHECK(p[4] == 0xFFFF && p[4 * 48] == 0xFFFF && p[48 * 24 + 24] == 0xFFFF && p[3 * 48 + 3] == 0xFFFF, "the rest stays");
    CHECK(p[1] != 0xFFFF && p[2] != 0 && p[1] == p[46] && p[1] == p[48] && p[2] == p[47 * 48 + 45], "mixed edge, the same in every corner");
    uint16_t q[9] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };
    svc_img_round_rgb565(q, 3, 3, 0, 0xFFFF);
    svc_img_round_rgb565(q, 3, 3, -5, 0xFFFF);
    svc_img_round_rgb565(q, 0, 3, 4, 0xFFFF);
    svc_img_round_rgb565(NULL, 3, 3, 4, 0xFFFF);
    CHECK(q[0] == 1 && q[4] == 5 && q[8] == 9, "nothing to round");
    svc_img_round_rgb565(q, 3, 3, 100, 0xFFFF);
    CHECK(q[1] == 2 && q[4] == 5 && q[7] == 8 && q[0] != 1, "radius limited to half the side");
}

/* REQ-0050 */
static void test_queue(void)
{
    static svc_imgq_t q;
    static svc_imgq_job_t j;
    const char *u = "https://i.scdn.co/image/a";
    CHECK(!svc_imgq_take(&q, &j), "empty");
    CHECK(svc_imgq_put(&q, 1, &q, u, 0) && svc_imgq_put(&q, 2, &q, u, 0) && !svc_imgq_put(&q, 1, &q, u, 0) && q.n == 2, "once each");
    CHECK(svc_imgq_put(&q, 3, &q, u, 2) && q.j[0].key == 3 && q.n == 3, "a candidate goes first");
    CHECK(!svc_imgq_put(&q, 3, &q, u, 2) && !svc_imgq_put(&q, 3, &q, u, 0) && q.n == 3, "already first");
    CHECK(svc_imgq_put(&q, 4, &q, u, 2) && q.j[0].key == 4 && q.j[1].key == 1 && q.n == 3, "the next candidate replaces it");
    CHECK(svc_imgq_put(&q, 2, &q, u, 2) && q.j[0].key == 2 && q.j[1].key == 1 && q.n == 2, "one that waits moves to the front");
    CHECK(svc_imgq_take(&q, &j) && j.key == 2 && j.choosers == 1u << 2 && j.owner == &q && !strcmp(j.url, u) && svc_imgq_take(&q, &j) && j.key == 1 &&
          !j.choosers && !svc_imgq_take(&q, &j), "order");
    svc_imgq_put(&q, 1, &q, u, 0);
    svc_imgq_put(&q, 10, &q, u, 1);
    CHECK(svc_imgq_put(&q, 20, &q, u, 2) && q.n == 3 && !svc_imgq_put(&q, 10, &q, u, 1) && !svc_imgq_put(&q, 20, &q, u, 2) && q.n == 3,
          "two knobs choose at a time: both pictures wait");
    CHECK(svc_imgq_put(&q, 11, &q, u, 1) && q.n == 3 && q.j[0].key == 11 && q.j[1].key == 20 && q.j[2].key == 1, "each drops only its own");
    CHECK(!svc_imgq_put(&q, 20, &q, u, 1) && q.n == 2 && q.j[0].key == 20 && q.j[0].choosers == (1u << 1 | 1u << 2),
          "another knob waits for it already: the old one goes");
    svc_imgq_drop(&q, 1, 0);
    svc_imgq_drop(&q, 2, 20);
    CHECK(q.n == 2, "nothing of its own to drop, or it is kept");
    svc_imgq_drop(&q, 2, 0);
    CHECK(q.n == 1 && q.j[0].key == 1, "it was chosen");
    svc_imgq_put(&q, 30, &q, u, 1);
    svc_imgq_put(&q, 30, &q, u, 2);
    svc_imgq_drop(&q, 1, 0);
    CHECK(q.n == 2 && q.j[0].key == 30, "one of two does not need it any more: the other one still does");
    svc_imgq_drop(&q, 2, 0);
    while (svc_imgq_take(&q, &j)) {
    }
    for (int i = 0; i < SVC_IMGQ_MAX; i++) {
        svc_imgq_put(&q, 100 + (uint64_t)i, NULL, u, 0);
    }
    CHECK(!svc_imgq_put(&q, 7, NULL, u, 0) && q.n == SVC_IMGQ_MAX, "full");
    CHECK(svc_imgq_put(&q, 7, NULL, u, 2) && q.n == SVC_IMGQ_MAX && q.j[0].key == 7 && q.j[1].key == 100 &&
          q.j[SVC_IMGQ_MAX - 1].key == 100 + SVC_IMGQ_MAX - 2, "full: a candidate takes the place of the last one");
    CHECK(svc_imgq_put(&q, 100 + SVC_IMGQ_MAX - 2, NULL, u, 2) && q.n == SVC_IMGQ_MAX - 1 && q.j[0].key == 100 + SVC_IMGQ_MAX - 2, "the last one moves");
}

/* REQ-0048: the keys that show the candidates around the one of the knob */
static void test_queue_keys(void)
{
    static svc_imgq_t q;
    const char *u = "https://i.scdn.co/image/a";
    svc_imgq_put(&q, 1, &q, u, 0);
    CHECK(svc_imgq_put(&q, 10, &q, u, SVC_IMGQ_KEY(0)) && svc_imgq_put(&q, 11, &q, u, SVC_IMGQ_KEY(1)) && svc_imgq_put(&q, 12, &q, u, SVC_IMGQ_KEY(11)) &&
          q.n == 4 && q.j[0].key == 10 && q.j[1].key == 11 && q.j[2].key == 12 && q.j[3].key == 1, "candidates in their order, then the rest");
    CHECK(svc_imgq_put(&q, 11, &q, u, 3) && q.n == 4 && q.j[0].key == 11 && q.j[1].key == 10 && q.j[2].key == 12, "the one of the knob goes first");
    CHECK(!svc_imgq_put(&q, 11, &q, u, SVC_IMGQ_KEY(1)) && !svc_imgq_put(&q, 11, &q, u, 0) && q.j[0].key == 11, "it stays first");
    /* the knob goes on: key 0 shows 11, key 1 shows 12, key 11 shows 13 */
    svc_imgq_put(&q, 11, &q, u, SVC_IMGQ_KEY(0));
    svc_imgq_put(&q, 12, &q, u, SVC_IMGQ_KEY(1));
    svc_imgq_put(&q, 13, &q, u, SVC_IMGQ_KEY(11));
    svc_imgq_put(&q, 12, &q, u, 3);
    CHECK(q.n == 4 && q.j[0].key == 12 && q.j[1].key == 11 && q.j[2].key == 13 && q.j[3].key == 1,
          "what moved to another key still waits, what left the screen does not");
    /* the same picture on two keys (songs of one album): the first key goes on to another one */
    svc_imgq_put(&q, 13, &q, u, SVC_IMGQ_KEY(0));
    svc_imgq_put(&q, 14, &q, u, SVC_IMGQ_KEY(11));
    CHECK(q.n == 4 && q.j[1].key == 13 && q.j[2].key == 14, "one key still shows it");
    for (int i = 0; i < 12; i++) {
        svc_imgq_drop(&q, SVC_IMGQ_KEY(i), 0);
    }
    svc_imgq_drop(&q, 3, 0);
    CHECK(q.n == 1 && q.j[0].key == 1, "it was chosen");
    for (int i = 1; i < SVC_IMGQ_MAX; i++) {
        svc_imgq_put(&q, 100 + (uint64_t)i, NULL, u, SVC_IMGQ_KEY(i));
    }
    CHECK(q.n == SVC_IMGQ_MAX && q.j[SVC_IMGQ_MAX - 1].key == 1, "all wait");
    CHECK(svc_imgq_put(&q, 7, NULL, u, SVC_IMGQ_KEY(20)) && q.n == SVC_IMGQ_MAX && q.j[SVC_IMGQ_MAX - 1].key == 7, "full: in place of one that nobody chooses by");
    CHECK(!svc_imgq_put(&q, 8, NULL, u, SVC_IMGQ_KEY(21)) && q.n == SVC_IMGQ_MAX, "full of candidates");
    CHECK(svc_imgq_put(&q, 9, NULL, u, 6) && q.j[0].key == 9 && q.n == SVC_IMGQ_MAX, "the one of a knob always fits");
}

int main(void)
{
    test_url();
    test_scale();
    test_fit();
    test_cache();
    test_round();
    test_queue();
    test_queue_keys();
    printf("svc_img_core: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
