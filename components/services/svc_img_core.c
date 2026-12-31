#include "svc_img_core.h"
#include <stdio.h>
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
    /* the part of the target that the whole picture covers (compare sw*dh with sh*dw: no floating point) */
    int w = dw, h = dh;
    if ((long)sw * dh > (long)sh * dw) {
        h = (int)((long)sh * dw / sw);
        h = h < 1 ? 1 : h;
    } else {
        w = (int)((long)sw * dh / sh);
        w = w < 1 ? 1 : w;
    }
    const int left = (dw - w) / 2, top = (dh - h) / 2;
    if (w < dw || h < dh) {
        memset(dst, 0, (size_t)dw * dh * sizeof(*dst));
    }
    for (int y = 0; y < h; y++) {
        int y0 = (int)((long)y * sh / h);
        int y1 = (int)((long)(y + 1) * sh / h);
        if (y1 <= y0) {
            y1 = y0 + 1;
        }
        for (int x = 0; x < w; x++) {
            int x0 = (int)((long)x * sw / w);
            int x1 = (int)((long)(x + 1) * sw / w);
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
            dst[(size_t)(top + y) * dw + left + x] = (uint16_t)((((r + n / 2) / n) << 11) | (((g + n / 2) / n) << 5) | ((b + n / 2) / n));
        }
    }
    return true;
}

uint64_t svc_img_key(const char *url)
{
    static const char *const CDN[] = { ".scdn.co", ".spotifycdn.com" };
    uint64_t h = 1469598103934665603ULL;
    const char *name = url ? url : "";
    const char *path = strncmp(name, "https://", 8) == 0 ? strchr(name + 8, '/') : NULL;
    for (size_t i = 0; path && i < sizeof(CDN) / sizeof(CDN[0]); i++) {
        const size_t n = strlen(CDN[i]);
        if ((size_t)(path - name) > 8 + n && !strncmp(path - n, CDN[i], n)) {
            name = path;
            break;
        }
    }
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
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

/* a of 16 parts p, the rest q (per channel) */
static uint16_t mix565(uint16_t p, uint16_t q, int a)
{
    const int r = ((p >> 11) * a + (q >> 11) * (16 - a) + 8) / 16;
    const int g = (((p >> 5) & 0x3f) * a + ((q >> 5) & 0x3f) * (16 - a) + 8) / 16;
    const int b = ((p & 0x1f) * a + (q & 0x1f) * (16 - a) + 8) / 16;
    return (uint16_t)(r << 11 | g << 5 | b);
}

void svc_img_round_rgb565(uint16_t *px, int w, int h, int radius, uint16_t bg)
{
    if (!px || w <= 0 || h <= 0) {
        return;
    }
    const int half = (w < h ? w : h) / 2;
    const int rad = radius < half ? radius : half;
    const int r8 = rad * 8;   /* in 1/8 px: each pixel is looked at in 4 x 4 points at 1, 3, 5, 7 eighths */
    for (int y = 0; y < rad; y++) {
        for (int x = 0; x < rad; x++) {
            int in = 0;
            for (int i = 0; i < 16; i++) {
                const int dx = r8 - (x * 8 + 1 + 2 * (i & 3)), dy = r8 - (y * 8 + 1 + 2 * (i >> 2));
                in += dx * dx + dy * dy <= r8 * r8;
            }
            if (in == 16) {
                continue;
            }
            uint16_t *c[4] = { &px[y * w + x], &px[y * w + w - 1 - x], &px[(h - 1 - y) * w + x], &px[(h - 1 - y) * w + w - 1 - x] };
            for (int k = 0; k < 4; k++) {
                *c[k] = mix565(*c[k], bg, in);
            }
        }
    }
}

static void imgq_remove(svc_imgq_t *q, int i)
{
    q->n--;
    memmove(&q->j[i], &q->j[i + 1], sizeof(q->j[0]) * (size_t)(q->n - i));
}

void svc_imgq_drop(svc_imgq_t *q, int chooser, uint64_t keep)
{
    for (int i = q->n - 1; i >= 0; i--) {
        if (q->j[i].chooser == chooser && q->j[i].key != keep) {
            imgq_remove(q, i);
        }
    }
}

bool svc_imgq_put(svc_imgq_t *q, uint64_t key, const char *url, int chooser)
{
    if (chooser) {
        svc_imgq_drop(q, chooser, key);
    }
    for (int i = 0; i < q->n; i++) {
        if (q->j[i].key == key && (!chooser || q->j[i].chooser)) {
            return false;
        }
    }
    for (int i = q->n - 1; chooser && i >= 0; i--) {   /* the picture waits behind others */
        if (q->j[i].key == key) {
            imgq_remove(q, i);
        }
    }
    if (q->n == SVC_IMGQ_MAX) {
        if (!chooser) {
            return false;
        }
        q->n--;   /* the last one asks again, too */
    }
    const int at = chooser ? 0 : q->n;
    memmove(&q->j[at + 1], &q->j[at], sizeof(q->j[0]) * (size_t)(q->n - at));
    q->n++;
    q->j[at].key = key;
    q->j[at].chooser = chooser;
    snprintf(q->j[at].url, sizeof(q->j[at].url), "%s", url);
    return true;
}

bool svc_imgq_take(svc_imgq_t *q, svc_imgq_job_t *out)
{
    if (q->n == 0) {
        return false;
    }
    *out = q->j[0];
    imgq_remove(q, 0);
    return true;
}
