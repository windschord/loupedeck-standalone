/*
 * Pure helpers of the web UI (no ESP-IDF headers): request guards and the bounded body reader. They are
 * unit tested on the host (components/webui/test).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- bounded body reader ---- */

#define WEBUI_RECV_TIMEOUT (-2)   /* recv callback result: socket read timed out, may be retried */

/** recv callback: bytes read (>0), 0/<0 on close/error, WEBUI_RECV_TIMEOUT on a read timeout. */
typedef int (*webui_recv_fn)(void *ctx, char *buf, size_t len);
/** Monotonic milliseconds. */
typedef uint32_t (*webui_now_ms_fn)(void *ctx);

typedef enum {
    WEBUI_READ_OK = 0,
    WEBUI_READ_ERR = -1,       /* connection closed / hard error */
    WEBUI_READ_TIMEOUT = -2,   /* too many consecutive timeouts or the overall deadline passed -> 408 */
} webui_read_result_t;

/**
 * Read exactly `total` bytes. The `max_timeouts`-th consecutive recv timeout ends the read (the counter resets
 * on progress) and the whole read must finish within `deadline_ms` (checked after every recv), so one slow
 * or silent client cannot occupy the single httpd worker forever. `sink` (optional) receives each chunk
 * (e.g. to stream to flash); when sink is NULL the data is stored at buf + got. Chunks are at most chunk_max
 * bytes (buf must hold at least chunk_max bytes when sink != NULL, else `total`).
 */
typedef bool (*webui_sink_fn)(void *ctx, const char *data, size_t len);
webui_read_result_t webui_read_full(webui_recv_fn recv, webui_now_ms_fn now, void *ctx, char *buf, size_t total,
                                    size_t chunk_max, unsigned max_timeouts, uint32_t deadline_ms,
                                    webui_sink_fn sink, void *sink_ctx);

/* ---- CSRF guard ---- */

/**
 * State-changing requests (POST/PUT/DELETE) must carry the custom header `X-LD-Request: 1` (a cross-origin
 * page cannot add it without a CORS preflight, which this server never answers positively) and, when the
 * browser sent an Origin header, that origin must be the page the request is addressed to (host[:port] of
 * Origin == Host header). `ld_header` / `origin` / `host` may be NULL when absent.
 */
bool webui_csrf_ok(const char *ld_header, const char *origin, const char *host);
/** Origin ("http://host:port") designates the same authority as the Host header value. */
bool webui_origin_matches_host(const char *origin, const char *host);
/**
 * The Host header (optional ":port") is an IP address or a name in ".local". Without credentials the check above does not stop
 * a web page whose own DNS name was pointed at this device (DNS rebinding: Origin == Host), so requests that are answered
 * without credentials must be addressed to a name that no outsider can register (REQ-0034).
 */
bool webui_host_is_local(const char *host);

/* ---- query ---- */

/**
 * The query of a request URI, if it is exactly "?key=<decimal number that fits 32 bits>": 1 and *out. 0: there is no query. -1: anything
 * else, so that a condition which cannot be read is never taken for none.
 */
int webui_query_u32(const char *uri, const char *key, uint32_t *out);

#ifdef __cplusplus
}
#endif
