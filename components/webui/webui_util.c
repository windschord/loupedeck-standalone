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
