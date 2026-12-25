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
    const uint32_t bit = 1u << chooser;
    for (int i = q->n - 1; i >= 0; i--) {
        if ((q->j[i].choosers & bit) && q->j[i].key != keep) {
            q->j[i].choosers &= ~bit;
            if (!q->j[i].choosers) {
                imgq_remove(q, i);
            }
        }
    }
}

/* 2 = a knob would choose it now, 1 = another candidate, 0 = nobody chooses by it */
static int imgq_rank(uint32_t choosers)
{
    return choosers & ((1u << SVC_IMGQ_KNOBS) - 1) ? 2 : choosers ? 1 : 0;
}

bool svc_imgq_put(svc_imgq_t *q, uint64_t key, const void *owner, const char *url, int chooser)
{
    uint32_t choosers = chooser ? 1u << chooser : 0;
    const int rank = imgq_rank(choosers);
    if (chooser) {
        svc_imgq_drop(q, chooser, key);
    }
    for (int i = 0; i < q->n; i++) {
        if (q->j[i].key != key) {
            continue;
        }
        choosers |= q->j[i].choosers;
        if (imgq_rank(q->j[i].choosers) >= rank) {
            q->j[i].choosers = choosers;
            return false;
        }
        imgq_remove(q, i);   /* it waits behind others */
        break;
    }
    int at = rank == 2 ? 0 : q->n;
    while (rank == 1 && at > 0 && !q->j[at - 1].choosers) {
        at--;
    }
    if (q->n == SVC_IMGQ_MAX) {
        if (at == q->n) {
            return false;
        }
        q->n--;   /* the last one asks again, too */
    }
    memmove(&q->j[at + 1], &q->j[at], sizeof(q->j[0]) * (size_t)(q->n - at));
    q->n++;
    q->j[at].key = key;
    q->j[at].owner = owner;
    q->j[at].choosers = choosers;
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
