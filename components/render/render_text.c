#include <stdlib.h>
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

const uint8_t rt_px[RT_SIZES] = { 10, 12, 14, 16, 18, 20, 28 };

/* Japanese is written without spaces: a line may break between two characters when one of them is one of these. */
static bool breaks_anywhere(uint32_t c)
{
    return (c >= 0x3000 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF01 && c <= 0xFF60);
}

/* ...but no line starts with one of these: 、 。 」 』 】 ァィゥェォッャュョ ぁぃぅぇぉっゃゅょ ー ・ ！ ） ， ． ： ； ？ */
static bool not_first(uint32_t c)
{
    static const uint16_t t[] = { 0x3001, 0x3002, 0x300D, 0x300F, 0x3011, 0x30A1, 0x30A3, 0x30A5, 0x30A7, 0x30A9, 0x30C3, 0x30E3, 0x30E5,
                                  0x30E7, 0x3041, 0x3043, 0x3045, 0x3047, 0x3049, 0x3063, 0x3083, 0x3085, 0x3087, 0x30FC, 0x30FB, 0xFF01,
                                  0xFF09, 0xFF0C, 0xFF0E, 0xFF1A, 0xFF1B, 0xFF1F };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        if (t[i] == c) {
            return true;
        }
    }
    return false;
}

/* Bytes of the character at s; an invalid one counts as a character of one byte. */
static size_t char_len(const char *s, uint32_t *cp)
{
    int l = decode((const unsigned char *)s, strlen(s), cp);
    if (l == 0) {
        *cp = 0xFFFD;
        return 1;
    }
    return (size_t)l;
}

/* Where a line may end, each one also where those before it say: between words, between Japanese characters, in a word that is too wide for a line of
 * its own, in every word, and also before a character that should start no line. */
enum { AT_WORDS, AT_JAPANESE, IN_WIDE_WORDS, IN_ALL_WORDS, ANYWHERE };

/* End of the piece that starts at s and may not be broken: a word, with AT_JAPANESE the characters up to the next place for a break,
 * from IN_ALL_WORDS one character and those after it that start no line, with ANYWHERE one character. */
static const char *piece_end(const char *s, int at)
{
    const bool jp = at >= AT_JAPANESE;
    uint32_t c, n;
    if (at >= IN_ALL_WORDS && *s && *s != ' ' && *s != '\n') {
        do {
            s += char_len(s, &c);
            char_len(s, &n);
        } while (at == IN_ALL_WORDS && *s && not_first(n));
        return s;
    }
    while (*s && *s != ' ' && *s != '\n') {
        s += char_len(s, &c);
        if (jp && *s && *s != ' ' && *s != '\n') {
            char_len(s, &n);
            if ((breaks_anywhere(c) || breaks_anywhere(n)) && !not_first(n)) {
                break;
            }
        }
    }
    return s;
}

#define LINE_MAX_BYTES 128
static const char DOTS[] = "...";

/* s[0..n) + tail as one line, measured in one call (kerning) */
static int line_width(const rt_fonts_t *f, int size, const char *s, size_t n, const char *tail)
{
    char b[LINE_MAX_BYTES];
    size_t t = strlen(tail);
    if (n + t >= sizeof(b)) {
        return 1 << 20;   /* no label is this long, and no screen this wide */
    }
    memcpy(b, s, n);
    memcpy(b + n, tail, t + 1);
    return f->width(f->ctx, size, b);
}

/* Longest start of s[0..n) that is at most w px wide with "..." behind it, without a space before the dots. */
static size_t cut(const rt_fonts_t *f, int size, const char *s, size_t n, int w)
{
    size_t best = 0;
    uint32_t c;
    for (size_t i = 0; i < n;) {
        i += char_len(s + i, &c);
        if (i <= n && c != ' ' && line_width(f, size, s, i, DOTS) <= w) {
            best = i;
        }
    }
    return best;
}

/* As much of the word s[0..n), which is wider than w px, as a line holds. A single character is not left for the next line: two are. */
static size_t head(const rt_fonts_t *f, int size, const char *s, size_t n, int w)
{
    size_t best = 0, before = 0;
    int chars = 0;
    uint32_t c;
    for (size_t i = 0; i < n; chars++) {
        i += char_len(s + i, &c);
        if (line_width(f, size, s, i, "") > w) {
            break;
        }
        before = best;
        best = i;
    }
    return chars > 2 && best + char_len(s + best, &c) == n ? before : best;
}

typedef struct {
    char *out;
    size_t cap, len;
} rt_out_t;

static void add(rt_out_t *o, const char *s, size_t n)
{
    if (o->len + n + 1 <= o->cap) {
        memcpy(o->out + o->len, s, n);
        o->len += n;
        o->out[o->len] = 0;
    }
}

/* Break the text into at most `max` lines of at most w px. Returns their number, or -1 when a piece is too wide or there are more lines. With
 * `dotted` everything is made to fit instead: such a piece and the last line end in "...". */
static int wrap(const char *p, int size, int w, int at, int max, bool dotted, const rt_fonts_t *f, rt_out_t *o)
{
    int lines = 0;
    o->len = 0;
    o->out[0] = 0;
    for (;;) {
        while (*p == ' ') {
            p++;
        }
        if (!*p) {
            return lines;
        }
        if (!dotted && lines >= max) {
            return -1;
        }
        const char *end = p, *next = p;   /* the line is p..end, the next one starts at `next` */
        bool dots = false;
        while (*next && *next != '\n') {
            const char *e = piece_end(next, at);
            if (line_width(f, size, p, (size_t)(e - p), "") > w) {
                if (end > p) {
                    break;
                }
                const size_t part = at >= IN_WIDE_WORDS ? head(f, size, p, (size_t)(e - p), w) : 0;
                if (part) {
                    end = next = p + part;
                    break;
                }
                if (!dotted) {
                    return -1;
                }
                end = p + cut(f, size, p, (size_t)(e - p), w);
                dots = true;
                next = e;
                while (*next == ' ') {
                    next++;
                }
                break;
            }
            end = next = e;
            while (*next == ' ') {
                next++;
            }
        }
        if (*next == '\n') {
            next++;
        }
        if (lines) {
            add(o, "\n", 1);
        }
        lines++;
        if (dotted && lines == max && !dots && next[strspn(next, " \n")]) {
            const char *all = p + strcspn(p, "\n");   /* as much of the rest as this line holds, also the start of a word that did not fit */
            end = p + cut(f, size, p, (size_t)(all - p), w);
            dots = true;
        }
        add(o, p, (size_t)(end - p));
        if (dots) {
            add(o, DOTS, sizeof(DOTS) - 1);
        }
        if (dotted && lines == max) {
            return lines;
        }
        p = next;
    }
}

int rt_fit(const char *text, int start, int min, int w, int h, const rt_fonts_t *f, char *out, size_t cap, int *lines)
{
    rt_out_t o = { .out = out, .cap = cap };
    const bool name = min >= RT_SIZES;
    int size = start < 0 ? 0 : start >= RT_SIZES ? RT_SIZES - 1 : start;
    for (;; size--) {
        const int last = name ? ANYWHERE : size <= RT_14 ? AT_JAPANESE : AT_WORDS;
        for (int at = AT_WORDS; at <= last; at++) {
            const int n = wrap(text, size, w, at, h / f->line_h(f->ctx, size), false, f, &o);
            if (n >= 0) {
                *lines = n;
                return size;
            }
        }
        if (size <= min || size == 0) {
            break;
        }
    }
    const int max = h / f->line_h(f->ctx, size);
    *lines = wrap(text, size, w, name ? IN_WIDE_WORDS : AT_JAPANESE, max > 1 ? max : 1, true, f, &o);
    return size;
}

bool rt_whole(const char *text, int size, int w, int h, const rt_fonts_t *f)
{
    char out[LINE_MAX_BYTES];
    rt_out_t o = { .out = out, .cap = sizeof(out) };
    for (int at = AT_WORDS; at <= ANYWHERE; at++) {
        if (wrap(text, size, w, at, h / f->line_h(f->ctx, size), false, f, &o) >= 0) {
            return true;
        }
    }
    return false;
}

uint32_t rt_run_ms(int over)
{
    return RT_RUN_HOLD_MS + (over > 0 ? (uint32_t)over * 1000u / RT_RUN_PX_S : 0) + RT_RUN_END_MS;
}

uint32_t rt_run_ahead(bool quick, int over)
{
    return quick && over > 0 ? RT_RUN_AHEAD_OP_MS : 0;   /* a name that does not move keeps its full time to be read */
}

int rt_run_offset(uint32_t ms, int over)
{
    if (over <= 0) {
        return 0;
    }
    const uint32_t t = ms % rt_run_ms(over);
    if (t < RT_RUN_HOLD_MS) {
        return 0;
    }
    const uint32_t px = (t - RT_RUN_HOLD_MS) * RT_RUN_PX_S / 1000;
    return px < (uint32_t)over ? (int)px : over;
}

bool rt_run_ended(uint32_t ms, uint32_t op_ms, int over)
{
    const uint32_t once = rt_run_ms(over);
    return ms / once > op_ms / once;
}

const char *rt_break_slash(const char *text, int w, const rt_fonts_t *f, char *buf, size_t cap)
{
    const char *slash = strchr(text, '/');
    if (!slash || strlen(text) + 2 > cap || f->width(f->ctx, RT_14, text) <= w) {
        return text;
    }
    const size_t head = (size_t)(slash + 1 - text);
    memcpy(buf, text, head);
    buf[head] = '\n';
    strcpy(buf + head + 1, slash + 1);
    return buf;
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

const char *rt_skip_symbol_line(const char *text, bool *had_symbol)
{
    char head[48];
    size_t n = rt_first_line_len(text);
    const size_t cut = n < sizeof(head) ? n : sizeof(head) - 1;
    memcpy(head, text, cut);
    head[cut] = 0;
    const bool sym = rt_is_symbol_line(head);
    if (had_symbol) {
        *had_symbol = sym;
    }
    return !sym ? text : text + n + (text[n] == '\n');
}

bool rt_dark_text_on(uint8_t r, uint8_t g, uint8_t b)
{
    return 299 * r + 587 * g + 114 * b > 110 * 1000;
}

bool rt_is_mark(const char *text)
{
    size_t n = 0;
    for (; text[n]; n++) {
        if (n == 2 || text[n] <= ' ' || text[n] > '~') {
            return false;
        }
    }
    return n > 0;
}
