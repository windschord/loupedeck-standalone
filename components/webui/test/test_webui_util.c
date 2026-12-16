/* Host tests for webui_util.c: bounded body reader, CSRF guard, TTF structural check. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "webui_util.h"

static int g_fail, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ------------------------------------------------------------------ scripted socket */
typedef struct {
    const int *script;   /* >0: deliver that many bytes (capped to the request), 0 close, <0 error, WEBUI_RECV_TIMEOUT */
    size_t n, pos;
    size_t delivered;
    uint32_t clock_ms, step_ms;   /* every recv advances the clock */
    size_t last_want;
    char fill;
} sock_t;

static int fake_recv(void *ctx, char *buf, size_t len)
{
    sock_t *s = ctx;
    s->clock_ms += s->step_ms;
    s->last_want = len;
    if (s->pos >= s->n) {
        return 0; /* script exhausted: peer closed */
    }
    int v = s->script[s->pos++];
    if (v > 0) {
        size_t k = (size_t)v < len ? (size_t)v : len;
        memset(buf, s->fill, k);
        s->delivered += k;
        return (int)k;
    }
    return v;
}
static uint32_t fake_now(void *ctx) { return ((sock_t *)ctx)->clock_ms; }

#define T WEBUI_RECV_TIMEOUT
static int run_read(const int *script, size_t n, size_t total, size_t chunk, unsigned max_to, uint32_t deadline, uint32_t step, size_t *delivered)
{
    sock_t s = { .script = script, .n = n, .step_ms = step, .fill = 'x' };
    char *buf = calloc(1, total + chunk + 1);
    int r = webui_read_full(fake_recv, fake_now, &s, buf, total, chunk, max_to, deadline, NULL, NULL);
    if (r == WEBUI_READ_OK) {
        for (size_t i = 0; i < total; i++) {
            if (buf[i] != 'x') { r = 99; break; }
        }
    }
    if (delivered) {
        *delivered = s.delivered;
    }
    free(buf);
    return r;
}

typedef struct { size_t total; int sink_calls; size_t sink_bytes; int fail_at; } sink_t;
static bool test_sink(void *ctx, const char *d, size_t len)
{
    (void)d;
    sink_t *k = ctx;
    k->sink_calls++;
    k->sink_bytes += len;
    return k->fail_at < 0 || k->sink_calls != k->fail_at;
}

static void test_read(void)
{
    {   static const int sc[] = { 10 };
        CHECK(run_read(sc, 1, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_OK, "single read"); }
    {   static const int sc[] = { 3, 3, 3, 1 };
        CHECK(run_read(sc, 4, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_OK, "fragmented read"); }
    {   static const int sc[] = { T, T, T, 10 };
        CHECK(run_read(sc, 4, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_OK, "3 timeouts are retried"); }
    {   static const int sc[] = { T, T, T, T, 10 };
        CHECK(run_read(sc, 5, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_TIMEOUT, "4th consecutive timeout -> 408"); }
    {   static const int sc[] = { T, T, T, 2, T, T, T, 8 };
        CHECK(run_read(sc, 8, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_OK, "progress resets the timeout counter"); }
    {   static const int sc[] = { T };
        CHECK(run_read(sc, 1, 10, 10, 0, 1000, 1, NULL) == WEBUI_READ_TIMEOUT, "max_timeouts=0: first timeout fails"); }
    {   static const int sc[] = { T, T, T, T, T, T, T, T, T, T, T, T };   /* never-ending silence is bounded, not endless */
        CHECK(run_read(sc, 12, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_TIMEOUT, "silent client terminates"); }
    {   static const int sc[] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };         /* slow trickle: each recv "takes" 400 ms, deadline 1 s */
        size_t d = 0;
        CHECK(run_read(sc, 10, 10, 10, 3, 1000, 400, &d) == WEBUI_READ_TIMEOUT && d < 10, "slow-loris trickle hits the overall deadline"); }
    {   static const int sc[] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
        CHECK(run_read(sc, 10, 10, 10, 3, 1000, 50, NULL) == WEBUI_READ_OK, "same trickle within the deadline succeeds"); }
    {   static const int sc[] = { 5, 0 };
        CHECK(run_read(sc, 2, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_ERR, "peer closes early"); }
    {   static const int sc[] = { 5, -1 };
        CHECK(run_read(sc, 2, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_ERR, "hard error"); }
    {   static const int sc[] = { -7 };
        CHECK(run_read(sc, 1, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_ERR, "other negative codes are errors, not timeouts"); }
    {   CHECK(run_read(NULL, 0, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_ERR, "script exhausted"); }
    {   static const int sc[] = { 0 };
        CHECK(run_read(sc, 1, 0, 1, 3, 1000, 1, NULL) == WEBUI_READ_OK, "total=0 reads nothing"); }
    {   sock_t s = { .script = (const int[]){ 4 }, .n = 1, .fill = 'y' };   /* chunk_max=0 means "total" */
        char buf[5] = { 0 };
        CHECK(webui_read_full(fake_recv, NULL, &s, buf, 4, 0, 3, 0, NULL, NULL) == WEBUI_READ_OK && s.last_want == 4 && !strcmp(buf, "yyyy"), "no clock, chunk_max=0"); }
    {   sock_t s = { .script = (const int[]){ 3 }, .n = 1, .fill = 'z' };    /* want is capped to what is left */
        char buf[16] = { 0 };
        CHECK(webui_read_full(fake_recv, NULL, &s, buf, 3, 16, 3, 0, NULL, NULL) == WEBUI_READ_OK && s.last_want == 3, "request capped to remaining"); }

    /* sink mode: data streams through a small buffer */
    {   static const int sc[] = { 2048, T, 2048, 904 };
        sock_t s = { .script = sc, .n = 4, .step_ms = 1, .fill = 'f' };
        sink_t k = { .fail_at = -1 };
        char chunk[2048];
        int r = webui_read_full(fake_recv, fake_now, &s, chunk, 5000, sizeof(chunk), 3, 1000, test_sink, &k);
        CHECK(r == WEBUI_READ_OK && k.sink_bytes == 5000 && k.sink_calls == 3 && s.last_want == 904, "sink streaming: r=%d bytes=%zu calls=%d", r, k.sink_bytes, k.sink_calls); }
    {   static const int sc[] = { 100, 100, 100 };
        sock_t s = { .script = sc, .n = 3, .step_ms = 1, .fill = 'f' };
        sink_t k = { .fail_at = 2 };
        char chunk[100];
        CHECK(webui_read_full(fake_recv, fake_now, &s, chunk, 300, sizeof(chunk), 3, 1000, test_sink, &k) == WEBUI_READ_ERR && k.sink_calls == 2, "sink failure (flash full) aborts"); }
}

/* a recv that over-delivers must be treated as an error, not as memory corruption */
static int evil_recv(void *ctx, char *buf, size_t len)
{
    (void)ctx; (void)buf;
    return (int)len + 100;
}
static void test_overdelivery(void)
{
    char buf[8];
    CHECK(webui_read_full(evil_recv, NULL, NULL, buf, 8, 8, 3, 0, NULL, NULL) == WEBUI_READ_ERR, "recv returning more than asked is an error");
}

/* ------------------------------------------------------------------ CSRF */
static void test_csrf(void)
{
    static const struct { const char *ld, *origin, *host; bool ok; const char *why; } t[] = {
        { "1", NULL, "192.168.1.5", true, "curl with header, no Origin" },
        { "1", "", "192.168.1.5", true, "empty Origin treated as absent" },
        { "1", "http://192.168.1.5", "192.168.1.5", true, "same origin" },
        { "1", "http://192.168.1.5:8080", "192.168.1.5:8080", true, "same origin with port" },
        { "1", "http://ld.local", "LD.local", true, "host names are case-insensitive" },
        { "1", "https://ld.local", "ld.local", true, "scheme is not compared (TLS terminator in front)" },
        { NULL, NULL, "192.168.1.5", false, "no header (simple request)" },
        { NULL, "http://192.168.1.5", "192.168.1.5", false, "same origin but no header" },
        { "", NULL, "h", false, "empty header" },
        { "0", NULL, "h", false, "header must be 1" },
        { "true", NULL, "h", false, "header must be exactly 1" },
        { "1 ", NULL, "h", false, "trailing space" },
        { "1", "http://evil.example", "192.168.1.5", false, "cross origin" },
        { "1", "http://192.168.1.5.evil.example", "192.168.1.5", false, "suffix host" },
        { "1", "http://192.168.1.5", "192.168.1.5:80", false, "port mismatch" },
        { "1", "http://192.168.1.5:81", "192.168.1.5", false, "port mismatch (origin has port)" },
        { "1", "null", "192.168.1.5", false, "opaque origin (sandboxed iframe, file://)" },
        { "1", "file://", "192.168.1.5", false, "file origin" },
        { "1", "chrome-extension://abc", "abc", false, "other scheme" },
        { "1", "http://", "", false, "empty authority" },
        { "1", "http://192.168.1.5", NULL, false, "Origin but no Host" },
        { "1", "http://192.168.1.5", "", false, "Origin but empty Host" },
        { "1", "http://192.168.1.5/path", "192.168.1.5", false, "Origin never has a path" },
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        CHECK(webui_csrf_ok(t[i].ld, t[i].origin, t[i].host) == t[i].ok, "csrf: %s", t[i].why);
    }
    CHECK(!webui_origin_matches_host(NULL, "h"), "origin NULL");
    CHECK(webui_origin_matches_host("HTTP://H", "h"), "scheme case-insensitive");
}

/* ------------------------------------------------------------------ TTF */
static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

/* Build "magic, numTables, tables..." with 4-char tags, each table 16 bytes long placed after the directory. */
static size_t make_ttf(uint8_t *out, uint32_t magic, const char *const *tags, unsigned n, size_t *file_size, uint32_t off_adjust)
{
    memset(out, 0, 12 + n * 16);
    put32(out, magic);
    out[4] = n >> 8; out[5] = (uint8_t)n;
    size_t dir_end = 12 + (size_t)n * 16;
    for (unsigned i = 0; i < n; i++) {
        uint8_t *e = out + 12 + (size_t)i * 16;
        memcpy(e, tags[i], 4);
        put32(e + 8, (uint32_t)(dir_end + (size_t)i * 16) + off_adjust);
        put32(e + 12, 16);
    }
    *file_size = dir_end + (size_t)n * 16;
    return dir_end;
}

static void test_ttf(void)
{
    static const char *const tt[] = { "cmap", "head", "hhea", "hmtx", "maxp", "glyf", "loca", "name" };
    static const char *const cff[] = { "cmap", "head", "hhea", "hmtx", "maxp", "CFF " };
    static const char *const nogly[] = { "cmap", "head", "hhea", "hmtx", "maxp", "name" };
    static const char *const nocmap[] = { "head", "hhea", "hmtx", "maxp", "glyf", "loca" };
    static const char *const glyf_only[] = { "cmap", "head", "hhea", "hmtx", "maxp", "glyf" };
    uint8_t buf[12 + 80 * 16];
    size_t fs, need = 0;
    const char *why = "";

    size_t de = make_ttf(buf, 0x00010000, tt, 8, &fs, 0);
    CHECK(webui_ttf_check(buf, de, fs, &need, &why) == 0, "valid TrueType: %s", why);
    CHECK(webui_ttf_check(buf, 4, fs, &need, &why) == 1 && need == 12, "needs the 12 byte header first (need=%zu)", need);
    CHECK(webui_ttf_check(buf, 12, fs, &need, &why) == 1 && need == de, "then the directory (need=%zu, dir=%zu)", need, de);
    CHECK(webui_ttf_check(buf, de - 1, fs, &need, &why) == 1 && need == de, "short directory");
    CHECK(webui_ttf_check(buf, 0, fs, NULL, NULL) == 1, "NULL out params are fine");

    de = make_ttf(buf, 0x74727565, tt, 8, &fs, 0);
    CHECK(webui_ttf_check(buf, de, fs, &need, &why) == 0, "'true' magic");
    de = make_ttf(buf, 0x4F54544F, cff, 6, &fs, 0);
    CHECK(webui_ttf_check(buf, de, fs, &need, &why) == 0, "OpenType-CFF: %s", why);
    de = make_ttf(buf, 0x4F54544F, tt, 8, &fs, 0);
    CHECK(webui_ttf_check(buf, de, fs, &need, &why) == -1, "OTTO without CFF table");
    de = make_ttf(buf, 0x00010000, cff, 6, &fs, 0);
    CHECK(webui_ttf_check(buf, de, fs, &need, &why) == 0, "sfnt 1.0 with a CFF table");
    de = make_ttf(buf, 0x00010000, nogly, 6, &fs, 0);
    CHECK(webui_ttf_check(buf, de, fs, &need, &why) == -1 && strstr(why, "outlines"), "no glyph outlines: %s", why);
    de = make_ttf(buf, 0x00010000, glyf_only, 6, &fs, 0);
    CHECK(webui_ttf_check(buf, de, fs, &need, &why) == -1, "glyf without loca");
    de = make_ttf(buf, 0x00010000, nocmap, 6, &fs, 0);
    CHECK(webui_ttf_check(buf, de, fs, &need, &why) == -1 && strstr(why, "required"), "cmap missing: %s", why);

    de = make_ttf(buf, 0x00010000, tt, 8, &fs, 1000000);
    CHECK(webui_ttf_check(buf, de, fs, &need, &why) == -1 && strstr(why, "outside"), "table beyond file: %s", why);
    de = make_ttf(buf, 0x00010000, tt, 8, &fs, 0);
    put32(buf + 12 + 8, 0xFFFFFFF8u);               /* offset near 2^32: off + len must not wrap around */
    CHECK(webui_ttf_check(buf, de, fs, &need, &why) == -1, "offset+length overflow");
    de = make_ttf(buf, 0x00010000, tt, 8, &fs, 0);
    put32(buf + 12 + 8, 4);                          /* table inside the directory itself */
    CHECK(webui_ttf_check(buf, de, fs, &need, &why) == -1 && strstr(why, "overlaps"), "overlap: %s", why);
    de = make_ttf(buf, 0x00010000, tt, 8, &fs, 0);
    put32(buf + 12 + 12, 0xFFFFFFFFu);               /* absurd length */
    CHECK(webui_ttf_check(buf, de, fs, &need, &why) == -1, "huge length");

    de = make_ttf(buf, 0x00010000, tt, 8, &fs, 0);
    CHECK(webui_ttf_check(buf, de, de - 1, &need, &why) == -1 && strstr(why, "directory"), "directory beyond file: %s", why);

    static const struct { uint32_t magic; } bad[] = { { 0 }, { 0x504B0304 }, { 0x89504E47 }, { 0x7F454C46 }, { 0x774F4646 /* wOFF */ }, { 0x00020000 }, { 0x74746366 /* ttcf */ } };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        de = make_ttf(buf, bad[i].magic, tt, 8, &fs, 0);
        CHECK(webui_ttf_check(buf, de, fs, &need, &why) == -1 && strstr(why, "magic"), "bad magic %08x: %s", (unsigned)bad[i].magic, why);
    }
    de = make_ttf(buf, 0x00010000, tt, 8, &fs, 0);
    buf[4] = 0; buf[5] = 4;
    CHECK(webui_ttf_check(buf, de, fs, &need, &why) == -1, "too few tables");
    buf[4] = 0; buf[5] = WEBUI_TTF_MAX_TABLES + 1;
    CHECK(webui_ttf_check(buf, de, 1 << 20, &need, &why) == -1, "too many tables");
    buf[4] = 0xff; buf[5] = 0xff;
    CHECK(webui_ttf_check(buf, de, 1 << 20, &need, &why) == -1, "65535 tables does not request a huge read");
}

int main(void)
{
    test_read();
    test_overdelivery();
    test_csrf();
    test_ttf();
    printf("test_webui_util: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
