/* Host test of the pure text helpers of the renderer (render_text.c). */
#include <stdio.h>
#include <string.h>
#include "render_text.h"
#include "builtin_icons.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* Fake font: ASCII 0x20..0x7E, and the private-use symbol U+F028 (volume). */
static bool ascii_sym(void *ctx, uint32_t cp)
{
    (void)ctx;
    return (cp >= 0x20 && cp < 0x7F) || cp == 0xF028;
}
static bool ascii_only(void *ctx, uint32_t cp)
{
    (void)ctx;
    return cp >= 0x20 && cp < 0x7F;
}
static bool no_dots(void *ctx, uint32_t cp)
{
    (void)ctx;
    return cp >= 0x41 && cp < 0x7F;
}
static int w8(void *ctx, const char *s)   /* 8 px per byte */
{
    (void)ctx;
    return (int)strlen(s) * 8;
}

static int wkern(void *ctx, const char *s)   /* 8 px per byte, -1 px for each "AV" pair: NOT additive over fragments */
{
    (void)ctx;
    int w = (int)strlen(s) * 8;
    for (const char *p = s; p[0] && p[1]; p++) {
        if (p[0] == 'A' && p[1] == 'V') {
            w--;
        }
    }
    return w;
}

static void san(const char *in, const char *want, int want_dropped, rt_glyph_fn f)
{
    char o[64];
    int d = -1;
    rt_sanitize(o, sizeof(o), in, f, NULL, &d);
    CHECK(!strcmp(o, want), "sanitize(\"%s\") = \"%s\", want \"%s\"", in, o, want);
    CHECK(d == want_dropped, "sanitize(\"%s\") dropped %d, want %d", in, d, want_dropped);
}

int main(void)
{
    san("Changes", "Changes", 0, ascii_sym);
    san("\xEF\x80\xA8\n58", "\xEF\x80\xA8\n58", 0, ascii_sym);                       /* symbol + text kept */
    san("\xEF\x80\xA8\n\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E", "\xEF\x80\xA8\n~", 3, ascii_sym);   /* Japanese only -> ~ */
    san("Song \xE6\x97\xA5\xE6\x9C\xAC  Live", "Song Live", 2, ascii_sym);              /* dropped, spaces collapse */
    san("  lead and trail  ", "lead and trail", 0, ascii_sym);
    san("a\xE3\x80\x80" "b", "a b", 0, ascii_sym);                                      /* ideographic space */
    san("\xEF\xBC\xA1\xEF\xBC\xA2", "AB", 0, ascii_sym);                                /* fullwidth AB -> ASCII */
    san("abc\xE2\x80\xA6", "abc...", 0, ascii_sym);                                     /* ellipsis not drawable -> "..." */
    san("abc\xE2\x80\xA6", "abc\xE2\x80\xA6", 0, NULL);                                 /* NULL predicate: all drawable */
    san("ab\x01" "c\x7f", "abc", 2, ascii_sym);                                          /* control characters */
    san("a\xff" "b", "ab", 1, ascii_sym);                                                /* invalid UTF-8 byte */
    san("a\xC0\x80" "b", "ab", 2, ascii_sym);                                            /* overlong */
    san("a\xED\xA0\x80" "b", "ab", 3, ascii_sym);                                        /* surrogate */
    san("   ", "", 0, ascii_sym);
    san("x\n\ny", "x\n\ny", 0, ascii_sym);
    san("", "", 0, ascii_sym);
    san(NULL, "", 0, ascii_sym);
    san("abc...", "abc", 3, no_dots);                                                    /* '.' not drawable: dropped */
    san("\xE2\x80\xA6", "~", 1, no_dots);                                                /* ellipsis and '.' both unavailable */
    san("\xE6\x97\xA5 x", "x", 1, ascii_only);

    char o[8];
    int d = 7;
    CHECK(rt_sanitize(o, sizeof(o), "abcdefghij", NULL, NULL, &d) == 7 && !strcmp(o, "abcdefg"), "cap respected: %s", o);
    CHECK(rt_sanitize(o, 2, "abc", NULL, NULL, NULL) == 1 && !strcmp(o, "a"), "tiny cap");
    CHECK(rt_sanitize(o, 1, "abc", NULL, NULL, NULL) == 0 && o[0] == 0, "cap 1");
    CHECK(rt_sanitize(NULL, 4, "abc", NULL, NULL, &d) == 0 && d == 0, "NULL dst");
    CHECK(rt_sanitize(o, 0, "abc", NULL, NULL, NULL) == 0, "cap 0");
    char tight[4];   /* a 3-byte character does not fit next to the NUL: nothing partial is written */
    CHECK(rt_sanitize(tight, sizeof(tight), "a\xE2\x80\xA6", NULL, NULL, NULL) == 1 && !strcmp(tight, "a"), "no partial char");

    char sp3[3];   /* "a" fits, the space + "b" does not: no trailing blank */
    CHECK(rt_sanitize(sp3, sizeof(sp3), "a b", NULL, NULL, NULL) == 1 && !strcmp(sp3, "a"), "no trailing space at the capacity limit: '%s'", sp3);
    char sp4[4];
    CHECK(rt_sanitize(sp4, sizeof(sp4), "a b", NULL, NULL, NULL) == 3 && !strcmp(sp4, "a b"), "space + char fit exactly");
    char sp4e[4];   /* ellipsis replacement: the space goes together with the "..." */
    CHECK(rt_sanitize(sp4e, sizeof(sp4e), "a \xE2\x80\xA6", ascii_sym, NULL, NULL) == 1 && !strcmp(sp4e, "a"), "no trailing space before '...': '%s'", sp4e);
    CHECK(rt_words_fit("Play Pause", 80, w8, NULL), "10 chars fit 80? words 5 chars = 40");
    CHECK(rt_words_fit("Play/Pause", 80, w8, NULL), "exactly 80");
    CHECK(!rt_words_fit("Play/Pause", 79, w8, NULL), "word wider");
    CHECK(!rt_words_fit("a\nVolumeX", 55, w8, NULL), "second line word wider");
    CHECK(rt_words_fit("", 1, w8, NULL) && rt_words_fit(NULL, 1, w8, NULL) && rt_words_fit("x", 1, NULL, NULL), "trivial");
    CHECK(rt_words_fit("  a  b ", 8, w8, NULL), "extra spaces");
    char longw[200];
    memset(longw, 'x', 150);
    longw[150] = 0;
    CHECK(!rt_words_fit(longw, 100, w8, NULL), "absurd word does not fit");
    CHECK(rt_words_fit(longw, 100000, w8, NULL), "absurd word fits a huge width");

    char w64[65];   /* one word of 63 + 1 bytes is ONE word: 64 * 8 = 512 > 504 */
    memset(w64, 'x', 64);
    w64[64] = 0;
    CHECK(!rt_words_fit(w64, 504, w8, NULL), "a word split across the measuring buffer is measured as a whole");
    CHECK(rt_words_fit(w64, 512, w8, NULL), "...and fits its exact width");
    char kw[65];   /* 62 x + "AV" = one word: 64 * 8 - 1 (kerning) = 511; summing fragments would give 512 */
    memset(kw, 'x', 62);
    memcpy(kw + 62, "AV", 3);
    CHECK(rt_words_fit(kw, 511, wkern, NULL), "a kerned word is measured in one call (fits its real width)");
    CHECK(!rt_words_fit(kw, 510, wkern, NULL), "...and not narrower");
    char kl[201];   /* longer than the stack buffer: still ONE call */
    memset(kl, 'x', 198);
    memcpy(kl + 198, "AV", 3);
    CHECK(rt_words_fit(kl, 200 * 8 - 1, wkern, NULL) && !rt_words_fit(kl, 200 * 8 - 2, wkern, NULL), "long kerned word");
    CHECK(rt_is_symbol_line("\xEF\x80\xA8"), "symbol");
    CHECK(rt_is_symbol_line("\xEF\x80\xA8\n58"), "only the first line counts");
    CHECK(rt_is_symbol_line(" \xEF\x80\xA8 "), "spaces around");
    CHECK(!rt_is_symbol_line("Vol"), "text");
    CHECK(!rt_is_symbol_line(""), "empty");
    CHECK(!rt_is_symbol_line(" "), "blank");
    CHECK(!rt_is_symbol_line(NULL), "NULL");
    CHECK(!rt_is_symbol_line("\xEF\x80\xA8" "a"), "mixed");
    CHECK(!rt_is_symbol_line("\xFF"), "invalid");
    CHECK(rt_first_line_len("ab\ncd") == 2 && rt_first_line_len("abc") == 3 && rt_first_line_len(NULL) == 0, "first line");

    /* the line a service dial puts above its text */
    bool sym;
    CHECK(!strcmp(rt_skip_symbol_line("\xEF\x80\xA8\nSong", &sym), "Song") && sym, "symbol line left out");
    CHECK(!rt_skip_symbol_line("\xEF\x80\xA8", &sym)[0] && sym, "nothing but the symbol");
    CHECK(!strcmp(rt_skip_symbol_line("Vol\n5", &sym), "Vol\n5") && !sym, "text stays");
    CHECK(!rt_skip_symbol_line("", NULL)[0], "empty text");
    CHECK(!strcmp(rt_skip_symbol_line(longw, &sym), longw) && !sym, "long first line");

    CHECK(rt_dark_text_on(0xfb, 0xbf, 0x24) && rt_dark_text_on(0x4a, 0xde, 0x80) && rt_dark_text_on(255, 255, 255), "black on light colours");
    CHECK(!rt_dark_text_on(0, 0, 0) && !rt_dark_text_on(0x1d, 0x40, 0xaf) && !rt_dark_text_on(0x90, 0, 0), "white on dark colours");

    /* REQ-0040: built-in icons */
    CHECK(BUILTIN_ICON_COUNT > 50, "icons");
    for (int i = 0; i < BUILTIN_ICON_COUNT; i++) {
        const builtin_icon_t *ic = &BUILTIN_ICONS[i];
        CHECK(i == 0 || strcmp(BUILTIN_ICONS[i - 1].name, ic->name) < 0, "sorted");
        CHECK(builtin_icon_find(ic->name) == ic, "every icon is found");
        static uint8_t px[BUILTIN_ICON_LARGE * BUILTIN_ICON_LARGE];
        for (int large = 0; large < 2; large++) {
            const int size = large ? BUILTIN_ICON_LARGE : BUILTIN_ICON_SMALL;
            builtin_icon_expand(large ? ic->large : ic->small, size, px);
            int opaque = 0;
            for (int p = 0; p < size * size; p++) {
                opaque += px[p] == 255;
            }
            CHECK(opaque > size && opaque < size * size / 2, "an icon is neither empty nor a block");
        }
    }
    CHECK(!builtin_icon_find(NULL) && !builtin_icon_find("") && !builtin_icon_find("zzz") && !builtin_icon_find("a"), "unknown names");
    const uint8_t mask[2] = { 0x0f, 0x81 };
    uint8_t four[4];
    builtin_icon_expand(mask, 2, four);
    CHECK(four[0] == 0 && four[1] == 255 && four[2] == 136 && four[3] == 17, "high nibble first");

    if (fails) {
        printf("%d FAILED\n", fails);
        return 1;
    }
    printf("render_text: all tests passed\n");
    return 0;
}
