#include <ctype.h>
#include <string.h>
#include <strings.h>
#include "webui_util.h"

/* REQ-0011: idle and total time limits on receiving a body */
webui_read_result_t webui_read_full(webui_recv_fn recv, webui_now_ms_fn now, void *ctx, char *buf, size_t total,
                                    size_t chunk_max, unsigned max_timeouts, uint32_t deadline_ms,
                                    webui_sink_fn sink, void *sink_ctx)
{
    uint32_t t0 = now ? now(ctx) : 0;
    size_t got = 0;
    unsigned timeouts = 0;
    if (chunk_max == 0) {
        chunk_max = total;
    }
    while (got < total) {
        size_t want = total - got < chunk_max ? total - got : chunk_max;
        char *dst = sink ? buf : buf + got;
        int r = recv(ctx, dst, want);
        if (now && (uint32_t)(now(ctx) - t0) > deadline_ms) {
            return WEBUI_READ_TIMEOUT;
        }
        if (r == WEBUI_RECV_TIMEOUT) {
            if (++timeouts >= max_timeouts) { /* the max_timeouts-th consecutive timeout fails (REQ-0011: 3 in a row -> 408) */
                return WEBUI_READ_TIMEOUT;
            }
            continue;
        }
        if (r <= 0 || (size_t)r > want) {
            return WEBUI_READ_ERR;
        }
        timeouts = 0;
        if (sink && !sink(sink_ctx, dst, (size_t)r)) {
            return WEBUI_READ_ERR;
        }
        got += (size_t)r;
    }
    return WEBUI_READ_OK;
}

/* ---- CSRF ---- */

bool webui_origin_matches_host(const char *origin, const char *host)
{
    if (!origin || !host || !host[0]) {
        return false;
    }
    const char *auth;
    if (strncasecmp(origin, "http://", 7) == 0) {
        auth = origin + 7;
    } else if (strncasecmp(origin, "https://", 8) == 0) {
        auth = origin + 8;
    } else {
        return false; /* "null", file://, chrome-extension://, ... */
    }
    return auth[0] && strcasecmp(auth, host) == 0;
}

static bool port_ok(const char *p)
{
    if (*p == 0) {
        return true;
    }
    return p[0] == ':' && p[1] && p[1 + strspn(p + 1, "0123456789")] == 0;
}

/* REQ-0034 */
bool webui_host_is_local(const char *host)
{
    static const char LOCAL[] = ".local";
    if (!host) {
        return false;
    }
    if (host[0] == '[') {   /* [IPv6] */
        const size_t n = strspn(host + 1, "0123456789abcdefABCDEF:.");
        return n >= 2 && host[1 + n] == ']' && port_ok(host + 2 + n);
    }
    const size_t len = strcspn(host, ":");
    if (!port_ok(host + len)) {
        return false;
    }
    if (len > sizeof(LOCAL) - 1 && strncasecmp(host + len - (sizeof(LOCAL) - 1), LOCAL, sizeof(LOCAL) - 1) == 0) {
        return true;
    }
    const char *p = host;   /* IPv4: exactly four numbers 0..255 */
    for (int i = 0; i < 4; i++) {
        const size_t d = strspn(p, "0123456789");
        unsigned v = 0;
        if (d == 0 || d > 3) {
            return false;
        }
        for (size_t k = 0; k < d; k++) {
            v = v * 10 + (unsigned)(p[k] - '0');
        }
        p += d;
        if (v > 255 || (i < 3 && *p++ != '.')) {
            return false;
        }
    }
    return p == host + len;
}

/* REQ-0010: check the X-LD-Request header and Origin */
bool webui_csrf_ok(const char *ld_header, const char *origin, const char *host)
{
    if (!ld_header || strcmp(ld_header, "1") != 0) {
        return false;
    }
    if (origin && origin[0]) {
        return webui_origin_matches_host(origin, host);
    }
    return true; /* no Origin: not a browser cross-site request (curl, scripts) */
}

int webui_query_u32(const char *uri, const char *key, uint32_t *out)
{
    const char *q = strchr(uri, '?');
    if (!q) {
        return 0;
    }
    const size_t kl = strlen(key);
    if (strncmp(q + 1, key, kl) != 0 || q[1 + kl] != '=') {
        return -1;
    }
    const char *p = q + 1 + kl + 1;
    uint64_t v = 0;
    const size_t digits = strspn(p, "0123456789");
    if (digits == 0 || digits > 10 || p[digits]) {
        return -1;
    }
    for (size_t i = 0; i < digits; i++) {
        v = v * 10 + (uint64_t)(p[i] - '0');
    }
    if (v > UINT32_MAX) {
        return -1;
    }
    *out = (uint32_t)v;
    return 1;
}
