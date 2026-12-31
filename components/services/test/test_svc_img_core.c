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

    /* REQ-0053: a wide picture is shown whole: 8x2 -> 4x4 keeps the first and the last column, black above and below */
    uint16_t wide[16];
    for (int y = 0; y < 2; y++) {
        for (int x = 0; x < 8; x++) {
            wide[y * 8 + x] = (uint16_t)(2 * x + 2) << 11;   /* red = 2, 4 .. 16 */
        }
    }
    uint16_t w4[16];
#define RED(c) (((c) >> 11) & 0x1f)
    memset(w4, 0xff, sizeof(w4));
    CHECK(svc_img_fit_rgb565(wide, 8, 2, w4, 4, 4), "wide");
    CHECK(RED(w4[4]) == 3 && RED(w4[7]) == 15, "both ends are there (%d %d)", RED(w4[4]), RED(w4[7]));
    CHECK(w4[0] == 0 && w4[3] == 0 && w4[8] == 0 && w4[15] == 0, "black above and below");

    /* a tall one: 2x8 -> 4x4 */
    uint16_t tall[16];
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 2; x++) {
            tall[y * 2 + x] = (uint16_t)(2 * y + 2) << 11;
        }
    }
    memset(w4, 0xff, sizeof(w4));
    CHECK(svc_img_fit_rgb565(tall, 2, 8, w4, 4, 4), "tall");
    CHECK(RED(w4[1]) == 3 && RED(w4[13]) == 15, "top and bottom are there");
    CHECK(w4[0] == 0 && w4[2] == 0 && w4[12] == 0 && w4[15] == 0, "black left and right");

    /* the size on a side screen: every edge of a square picture is still there */
    for (int i = 0; i < 300 * 300; i++) {
        big[i] = 0;
    }
    for (int i = 0; i < 300; i++) {
        for (int j = 0; j < 9; j++) {
            big[i + 300 * j] = big[i + 300 * (299 - j)] = big[i * 300 + j] = big[i * 300 + 299 - j] = 0xF800;
        }
    }
    static uint16_t side[44 * 44];
    CHECK(svc_img_fit_rgb565(big, 300, 300, dst, 90, 90) && svc_img_fit_rgb565(dst, 90, 90, side, 44, 44), "300 -> 90 -> 44");
    int lost = 0;
    for (int i = 0; i < 44; i++) {
        lost += RED(side[i]) < 20 || RED(side[43 * 44 + i]) < 20 || RED(side[i * 44]) < 20 || RED(side[i * 44 + 43]) < 20;
    }
    CHECK(lost == 0, "the border of the picture is whole (%d lost)", lost);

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
    CHECK(svc_img_key("https://image-cdn-ak.spotifycdn.com/image/x") == svc_img_key("https://image-cdn-fa.spotifycdn.com/image/x"), "one picture, two hosts");
    CHECK(svc_img_key("https://image-cdn-ak.spotifycdn.com/image/x") != svc_img_key("https://image-cdn-ak.spotifycdn.com/image/y"), "another picture");
    CHECK(svc_img_key("https://a.example/image/x") != svc_img_key("https://b.example/image/x") &&
          svc_img_key("https://a.example/.scdn.co/x") != svc_img_key("https://b.example/.scdn.co/x") && svc_img_key("https://a.b") != svc_img_key("https://a.c"),
          "of others, the host counts");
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
    CHECK(svc_imgq_put(&q, 1, u, 0) && svc_imgq_put(&q, 2, u, 0) && !svc_imgq_put(&q, 1, u, 0) && q.n == 2, "once each");
    CHECK(svc_imgq_put(&q, 3, u, 2) && q.j[0].key == 3 && q.n == 3, "a candidate goes first");
    CHECK(!svc_imgq_put(&q, 3, u, 2) && !svc_imgq_put(&q, 3, u, 0) && q.n == 3, "already first");
    CHECK(svc_imgq_put(&q, 4, u, 2) && q.j[0].key == 4 && q.j[1].key == 1 && q.n == 3, "the next candidate replaces it");
    CHECK(svc_imgq_put(&q, 2, u, 2) && q.j[0].key == 2 && q.j[1].key == 1 && q.n == 2, "one that waits moves to the front");
    CHECK(svc_imgq_take(&q, &j) && j.key == 2 && j.chooser == 2 && !strcmp(j.url, u) && svc_imgq_take(&q, &j) && j.key == 1 &&
          !j.chooser && !svc_imgq_take(&q, &j), "order");
    svc_imgq_put(&q, 1, u, 0);
    svc_imgq_put(&q, 10, u, 1);
    CHECK(svc_imgq_put(&q, 20, u, 2) && q.n == 3 && !svc_imgq_put(&q, 10, u, 1) && !svc_imgq_put(&q, 20, u, 2) && q.n == 3,
          "two knobs choose at a time: both pictures wait");
    CHECK(svc_imgq_put(&q, 11, u, 1) && q.n == 3 && q.j[0].key == 11 && q.j[1].key == 20 && q.j[2].key == 1, "each drops only its own");
    CHECK(!svc_imgq_put(&q, 20, u, 1) && q.n == 2 && q.j[0].key == 20 && q.j[0].chooser == 2, "another knob waits for it already: the old one goes");
    svc_imgq_drop(&q, 1, 0);
    svc_imgq_drop(&q, 2, 20);
    CHECK(q.n == 2, "nothing of its own to drop, or it is kept");
    svc_imgq_drop(&q, 2, 0);
    CHECK(q.n == 1 && q.j[0].key == 1, "it was chosen");
    while (svc_imgq_take(&q, &j)) {
    }
    for (int i = 0; i < SVC_IMGQ_MAX; i++) {
        svc_imgq_put(&q, 100 + (uint64_t)i, u, 0);
    }
    CHECK(!svc_imgq_put(&q, 7, u, 0) && q.n == SVC_IMGQ_MAX, "full");
    CHECK(svc_imgq_put(&q, 7, u, 2) && q.n == SVC_IMGQ_MAX && q.j[0].key == 7 && q.j[1].key == 100 &&
          q.j[SVC_IMGQ_MAX - 1].key == 100 + SVC_IMGQ_MAX - 2, "full: a candidate takes the place of the last one");
    CHECK(svc_imgq_put(&q, 100 + SVC_IMGQ_MAX - 2, u, 2) && q.n == SVC_IMGQ_MAX - 1 && q.j[0].key == 100 + SVC_IMGQ_MAX - 2, "the last one moves");
}

int main(void)
{
    test_url();
    test_scale();
    test_fit();
    test_cache();
    test_round();
    test_queue();
    printf("svc_img_core: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
