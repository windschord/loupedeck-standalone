/* Host tests for webui_util.c: bounded body reader, CSRF guard. */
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

/* REQ-0011 */
static void test_read(void)
{
    {   static const int sc[] = { 10 };
        CHECK(run_read(sc, 1, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_OK, "single read"); }
    {   static const int sc[] = { 3, 3, 3, 1 };
        CHECK(run_read(sc, 4, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_OK, "fragmented read"); }
    {   static const int sc[] = { T, T, 10 };
        CHECK(run_read(sc, 3, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_OK, "2 timeouts are retried"); }
    {   static const int sc[] = { T, T, T, 10 };
        CHECK(run_read(sc, 4, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_TIMEOUT, "3rd consecutive timeout -> 408"); }
    {   static const int sc[] = { T, T, 2, T, T, 8 };
        CHECK(run_read(sc, 6, 10, 10, 3, 1000, 1, NULL) == WEBUI_READ_OK, "progress resets the timeout counter"); }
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

/* REQ-0010 */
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

/* REQ-0034: names under which the API may answer without credentials (no name that an outsider can register) */
static void test_host_is_local(void)
{
    static const struct { const char *host; bool ok; } t[] = {
        { "192.168.1.5", true }, { "192.168.1.5:80", true }, { "0.0.0.0", true }, { "255.255.255.255", true },
        { "loupedeck-standalone.local", true }, { "Loupedeck-Standalone.LOCAL:8080", true },
        { "[fe80::1]", true }, { "[::ffff:192.168.1.5]:80", true },
        { NULL, false }, { "", false }, { ":80", false }, { "evil.example", false }, { "evil.example:80", false },
        { "192.168.1.5.evil.example", false }, { "192.168.1.5.", false }, { "192.168.1", false }, { "192.168.1.256", false },
        { "192.168.1.5.6", false }, { "1921.168.1.5", false }, { "192.168.1.5:", false }, { "192.168.1.5:80a", false },
        { "192.168.1.5 ", false }, { "192..1.5", false }, { "3232235781", false }, { "0x7f.0.0.1", false },
        { ".local", false }, { "local", false }, { "evil.example?.local.example", false }, { "xlocal", false },
        { "a.local.evil.example", false }, { "a.local:80:80", false }, { "a.local.", false },
        { "[fe80::1", false }, { "[]", false }, { "[evil.example]", false }, { "[fe80::1]x", false }, { "[fe80::1]:", false },
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        CHECK(webui_host_is_local(t[i].host) == t[i].ok, "host: %s", t[i].host ? t[i].host : "(none)");
    }
}

/* DELETE /api/pc?pairing=N: a condition that cannot be read must not become "no condition" */
static void test_query_u32(void)
{
    static const struct { const char *uri; int r; uint32_t v; } t[] = {
        { "/api/pc", 0, 7 }, { "/api/pc?pairing=0", 1, 0 }, { "/api/pc?pairing=42", 1, 42 }, { "/api/pc?pairing=4294967295", 1, UINT32_MAX },
        { "/api/pc?pairing=4294967296", -1, 7 }, { "/api/pc?pairing=99999999999999999999", -1, 7 }, { "/api/pc?pairing=", -1, 7 },
        { "/api/pc?", -1, 7 }, { "/api/pc?pairing", -1, 7 }, { "/api/pc?pairings=1", -1, 7 }, { "/api/pc?other=1", -1, 7 },
        { "/api/pc?pairing=-1", -1, 7 }, { "/api/pc?pairing=1x", -1, 7 }, { "/api/pc?pairing=1&pairing=2", -1, 7 },
        { "/api/pc?pairing=undefined", -1, 7 },
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        uint32_t v = 7;
        CHECK(webui_query_u32(t[i].uri, "pairing", &v) == t[i].r && v == t[i].v, "query: %s", t[i].uri);
    }
}

int main(void)
{
    test_query_u32();
    test_read();
    test_overdelivery();
    test_csrf();
    test_host_is_local();
    printf("test_webui_util: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
