#include <string.h>
#include "render_text.h"

/* Decode one UTF-8 sequence at s (n bytes left). Returns its length, or 0 when invalid (overlong, surrogate, > U+10FFFF). */
static int decode(const unsigned char *s, size_t n, uint32_t *cp)
{
    if (n == 0) {
        return 0;
    }
    if (s[0] < 0x80) {
        *cp = s[0];
        return 1;
    }
    int len = (s[0] & 0xE0) == 0xC0 ? 2 : (s[0] & 0xF0) == 0xE0 ? 3 : (s[0] & 0xF8) == 0xF0 ? 4 : 0;
    if (len == 0 || (size_t)len > n) {
        return 0;
    }
    uint32_t c = s[0] & (0xFF >> (len + 1));
    for (int i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) {
            return 0;
        }
        c = (c << 6) | (s[i] & 0x3F);
    }
    static const uint32_t minv[5] = { 0, 0, 0x80, 0x800, 0x10000 };
    if (c < minv[len] || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
        return 0;
    }
    *cp = c;
    return len;
}

static size_t encode(uint32_t c, char *o)
{
    if (c < 0x80) {
        o[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (char)(0xC0 | (c >> 6));
        o[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | (c >> 12));
        o[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        o[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (c >> 18));
    o[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((c >> 6) & 0x3F));
    o[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

static bool drawable(rt_glyph_fn has, void *ctx, uint32_t cp)
{
    return !has || has(ctx, cp);
}

size_t rt_sanitize(char *dst, size_t cap, const char *src, rt_glyph_fn has, void *ctx, int *dropped)
{
    int nd = 0;
    if (dropped) {
        *dropped = 0;
    }
    if (!dst || cap == 0) {
        return 0;
    }
    size_t o = 0;                 /* bytes written (always leaves room for the NUL) */
    size_t line_start = 0;        /* offset of the current line in dst */
    bool line_src = false;        /* the current line had some source text */
    bool pend_space = false;
    size_t n = src ? strlen(src) : 0;
    const unsigned char *p = (const unsigned char *)(src ? src : "");

#define EMIT(buf, len) do { if (o + (len) + 1 <= cap) { memcpy(dst + o, (buf), (len)); o += (len); } else { goto done; } } while (0)
#define END_LINE() do { \
        if (o == line_start && line_src) { EMIT("~", 1); } \
        line_src = false; pend_space = false; } while (0)

    while (n > 0) {
        uint32_t cp = 0;
        int l = decode(p, n, &cp);
        if (l == 0) {          /* invalid byte: skip it */
            p++;
            n--;
            nd++;
            continue;
        }
        p += l;
        n -= (size_t)l;
        if (cp == '\n') {
            END_LINE();
            EMIT("\n", 1);
            line_start = o;
            continue;
        }
        if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0)) {
            nd++;
            continue;
        }
        if (cp == 0x3000 || cp == 0x20) {
            pend_space = o > line_start;   /* leading spaces vanish, runs collapse, trailing ones are never written */
            continue;
        }
        line_src = true;
        char tmp[4];
        size_t tl;
        if (!drawable(has, ctx, cp)) {
            if (cp == 0x2026 && drawable(has, ctx, '.')) {
                bool sp = pend_space && o > line_start;
                if (o + (sp ? 1u : 0u) + 3 + 1 > cap) {   /* the space and the text go together: no trailing blank */
                    goto done;
                }
                if (sp) {
                    EMIT(" ", 1);
                }
                pend_space = false;
                EMIT("...", 3);
                continue;
            }
            if (cp >= 0xFF01 && cp <= 0xFF5E && drawable(has, ctx, cp - 0xFF01 + 0x21)) {
                cp = cp - 0xFF01 + 0x21;
            } else {
                nd++;
                continue;
            }
        }
        tl = encode(cp, tmp);
        if (o + (pend_space ? 1u : 0u) + tl + 1 > cap) {   /* the space and the character go together: no trailing blank */
            goto done;
        }
        if (pend_space) {
            EMIT(" ", 1);
            pend_space = false;
        }
        EMIT(tmp, tl);
    }
    END_LINE();
done:
#undef EMIT
#undef END_LINE
    dst[o] = 0;
    if (dropped) {
        *dropped = nd;
    }
    return o;
}

bool rt_words_fit(const char *text, int max_w, rt_width_fn width, void *ctx)
{
    if (!text || !width) {
        return true;
    }
    char w[64];
    size_t n = 0;
    long acc = 0;   /* width of the pieces of the current word measured so far */
    for (const char *p = text;; p++) {
        if (*p == 0 || *p == ' ' || *p == '\n') {
            if (n > 0) {
                w[n] = 0;
                acc += width(ctx, w);
                n = 0;
            }
            if (acc > max_w) {
                return false;
            }
            acc = 0;
            if (*p == 0) {
                return true;
            }
        } else if (n < sizeof(w) - 1) {
            w[n++] = *p;
        } else {   /* a long word is measured in pieces (cut at a character boundary) and the widths are added up */
            size_t keep = 0;
            if (((unsigned char)*p & 0xC0) == 0x80) {   /* *p continues a character that started inside w */
                size_t k = n;
                while (k > 0 && ((unsigned char)w[k - 1] & 0xC0) == 0x80) {
                    k--;
                }
                if (k > 0) {
                    k--;   /* the lead byte */
                }
                keep = n - k;
                if (k == 0) {
                    keep = 0;   /* (no boundary at all: invalid text, measure as is) */
                }
            }
            char carry[sizeof(w)];
            memcpy(carry, w + n - keep, keep);
            w[n - keep] = 0;
            acc += width(ctx, w);
            if (acc > max_w) {
                return false;
            }
            memcpy(w, carry, keep);
            n = keep;
            w[n++] = *p;
        }
    }
}

bool rt_is_symbol_line(const char *s)
{
    if (!s) {
        return false;
    }
    size_t n = rt_first_line_len(s);
    const unsigned char *p = (const unsigned char *)s;
    bool any = false;
    while (n > 0) {
        uint32_t cp = 0;
        int l = decode(p, n, &cp);
        if (l == 0) {
            return false;
        }
        if (cp != ' ') {
            if (cp < 0xE000 || cp > 0xF8FF) {
                return false;
            }
            any = true;
        }
        p += l;
        n -= (size_t)l;
    }
    return any;
}

size_t rt_first_line_len(const char *s)
{
    if (!s) {
        return 0;
    }
    const char *e = strchr(s, '\n');
    return e ? (size_t)(e - s) : strlen(s);
}
