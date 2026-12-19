#include "svc_img_core.h"
#include <string.h>

bool svc_img_url_ok(const char *url)
{
    if (!url || strncmp(url, "https://", 8) != 0) {
        return false;
    }
    size_t n = strlen(url);
    if (n <= 8 || n >= SVC_IMG_URL_MAX) {
        return false;
    }
    for (size_t i = 8; i < n; i++) {
        unsigned char c = (unsigned char)url[i];
        if (c <= ' ' || c >= 0x7f || c == '"' || c == '\\' || c == '\'') {
            return false;
        }
    }
    return true;
}

int svc_img_pick_scale(int w, int h, int target)
{
    int s = 0;
    while (s < 3 && (w >> (s + 1)) >= target && (h >> (s + 1)) >= target) {
        s++;
    }
    return s;
}

static inline unsigned r5(uint16_t c) { return (c >> 11) & 0x1f; }
static inline unsigned g6(uint16_t c) { return (c >> 5) & 0x3f; }
static inline unsigned b5(uint16_t c) { return c & 0x1f; }

bool svc_img_fit_rgb565(const uint16_t *src, int sw, int sh, uint16_t *dst, int dw, int dh)
{
    if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || sw > 4096 || sh > 4096) {
        return false;
    }
    /* centre crop of the source to the aspect ratio dw:dh (compare sw*dh with sh*dw: no floating point) */
    int cx = 0, cy = 0, cw = sw, ch = sh;
    if ((long)sw * dh > (long)sh * dw) {
        cw = (int)((long)sh * dw / dh);
        if (cw < 1) {
            cw = 1;
        }
        cx = (sw - cw) / 2;
    } else if ((long)sw * dh < (long)sh * dw) {
        ch = (int)((long)sw * dh / dw);
        if (ch < 1) {
            ch = 1;
        }
        cy = (sh - ch) / 2;
    }
    for (int y = 0; y < dh; y++) {
        int y0 = cy + (int)((long)y * ch / dh);
        int y1 = cy + (int)((long)(y + 1) * ch / dh);
        if (y1 <= y0) {
            y1 = y0 + 1;
        }
        for (int x = 0; x < dw; x++) {
            int x0 = cx + (int)((long)x * cw / dw);
            int x1 = cx + (int)((long)(x + 1) * cw / dw);
            if (x1 <= x0) {
                x1 = x0 + 1;
            }
            unsigned long r = 0, g = 0, b = 0, n = 0;
            for (int yy = y0; yy < y1; yy++) {
                const uint16_t *row = src + (size_t)yy * sw;
                for (int xx = x0; xx < x1; xx++) {
                    r += r5(row[xx]);
                    g += g6(row[xx]);
                    b += b5(row[xx]);
                    n++;
                }
            }
            dst[(size_t)y * dw + x] = (uint16_t)((((r + n / 2) / n) << 11) | (((g + n / 2) / n) << 5) | ((b + n / 2) / n));
        }
    }
    return true;
}

uint64_t svc_img_key(const char *url)
{
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)(url ? url : ""); *p; p++) {
        h = (h ^ *p) * 1099511628211ULL;
    }
    return h ? h : 1;
}

int svc_imgc_find(const svc_imgc_slot_t *s, int n, uint64_t key)
{
    for (int i = 0; s && key && i < n; i++) {
        if (s[i].key == key) {
            return i;
        }
    }
    return -1;
}

int svc_imgc_victim(const svc_imgc_slot_t *s, int n)
{
    if (!s || n <= 0) {
        return -1;
    }
    int best = 0;
    for (int i = 0; i < n; i++) {
        if (s[i].key == 0) {
            return i;
        }
        if ((int32_t)(s[i].used - s[best].used) < 0) {   /* wrap-safe "older than" */
            best = i;
        }
    }
    return best;
}
