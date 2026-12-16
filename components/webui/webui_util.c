#include <ctype.h>
#include <string.h>
#include <strings.h>
#include "webui_util.h"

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
            if (++timeouts > max_timeouts) {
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

/* ---- TTF ---- */

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

int webui_ttf_check(const uint8_t *p, size_t have, size_t file_size, size_t *need, const char **why)
{
    if (why) {
        *why = "";
    }
#define REJECT(msg) do { if (why) *why = (msg); return -1; } while (0)
    if (have < 12) {
        if (need) {
            *need = 12;
        }
        return 1;
    }
    uint32_t magic = be32(p);
    bool cff = magic == 0x4F54544Fu; /* 'OTTO' */
    if (magic != 0x00010000u && magic != 0x74727565u /* 'true' */ && !cff) {
        REJECT("not a TrueType/OpenType font (bad magic)");
    }
    unsigned n = ((unsigned)p[4] << 8) | p[5];
    if (n < 5 || n > WEBUI_TTF_MAX_TABLES) {
        REJECT("bad table count");
    }
    size_t dir_end = 12 + (size_t)n * 16;
    if (dir_end > file_size) {
        REJECT("table directory exceeds file");
    }
    if (have < dir_end) {
        if (need) {
            *need = dir_end;
        }
        return 1;
    }
    static const char *const req[] = { "cmap", "head", "hhea", "hmtx", "maxp" };
    bool seen_req[5] = { false };
    bool glyf = false, loca = false, cff_tbl = false;
    for (unsigned i = 0; i < n; i++) {
        const uint8_t *e = p + 12 + (size_t)i * 16;
        uint32_t off = be32(e + 8), len = be32(e + 12);
        if (off > file_size || len > file_size - off) {
            REJECT("table outside file");
        }
        if (off < dir_end) {
            REJECT("table overlaps directory");
        }
        for (size_t r = 0; r < 5; r++) {
            if (memcmp(e, req[r], 4) == 0) {
                seen_req[r] = true;
            }
        }
        glyf = glyf || memcmp(e, "glyf", 4) == 0;
        loca = loca || memcmp(e, "loca", 4) == 0;
        cff_tbl = cff_tbl || memcmp(e, "CFF ", 4) == 0;
    }
    for (size_t r = 0; r < 5; r++) {
        if (!seen_req[r]) {
            REJECT("required font table missing");
        }
    }
    if (!((glyf && loca) || cff_tbl)) {
        REJECT("no glyph outlines (glyf/loca or CFF)");
    }
    if (cff && !cff_tbl) {
        REJECT("OpenType-CFF without CFF table");
    }
    return 0;
#undef REJECT
}
