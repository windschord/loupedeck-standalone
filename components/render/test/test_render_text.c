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
/* Fake fonts: a character is as wide as half the size, a Japanese one (3 bytes) as the size; a line is 2 px higher than the size. */
static int fw(void *ctx, int size, const char *s)
{
    (void)ctx;
    int n = 0;
    for (; *s; s++) {
        n += ((unsigned char)*s & 0xC0) == 0x80 ? 0 : (unsigned char)*s >= 0xE0 ? 2 : 1;
    }
    return n * rt_px[size] / 2;
}
static int fh(void *ctx, int size)
{
    (void)ctx;
    return rt_px[size] + 2;
}

static void fit(const char *text, int start, int min, int w, int h, int size, const char *want)
{
    static const rt_fonts_t f = { fw, fh, NULL };
    char out[128];
    int lines = -1, n = 0;
    const int got = rt_fit(text, start, min, w, h, &f, out, sizeof(out), &lines);
    for (const char *c = want; *want && c; c = strchr(c, '\n'), c = c ? c + 1 : NULL) {
        n++;
    }
    CHECK(got == size && lines == n && !strcmp(out, want), "'%s' in %dx%d: size %d '%s' (%d lines), want %d '%s'", text, w, h, got, out, lines, size,
          want);
}

/* REQ-0056: what a service sends to a side screen */
static void test_service(void)
{
    static const rt_fonts_t f = { fw, fh, NULL };
    char buf[16];
    CHECK(!strcmp(rt_break_slash("1:23/3:45", 46, &f, buf, sizeof(buf)), "1:23/\n3:45"), "seek position");
    CHECK(!strcmp(rt_break_slash("a/b/cdefg", 46, &f, buf, sizeof(buf)), "a/\nb/cdefg"), "the first one");
    const char *same[] = { "0:05/3", "12345678", "", "a/" };
    for (size_t i = 0; i < sizeof(same) / sizeof(same[0]); i++) {
        CHECK(rt_break_slash(same[i], 46, &f, buf, sizeof(buf)) == same[i], "'%s' stays", same[i]);
    }
    const char *big = "1234567/8901234";   /* 15 characters, a line break and the end: 17 bytes */
    CHECK(rt_break_slash(big, 46, &f, buf, sizeof(buf)) == big, "no room: unchanged, nothing written past the end");
    fit("1:23/\n3:45", RT_20, RT_10, 46, 42, RT_18, "1:23/\n3:45");
    fit("1:12:34/\n1:23:45", RT_20, RT_10, 50, 42, RT_12, "1:12:34/\n1:23:45");
}

/* REQ-0056 */
static void test_fit(void)
{
    static const rt_fonts_t fonts = { fw, fh, NULL };
    /* a word of the device itself is never broken: the size goes down until it fits, by one step at a time */
    fit("Music", RT_20, RT_10, 76, 76, RT_20, "Music");
    fit("Speaker", RT_20, RT_10, 70, 76, RT_20, "Speaker");      /* exactly as wide as the box */
    fit("Speaker", RT_20, RT_10, 69, 76, RT_18, "Speaker");
    fit("SmartHome", RT_14, RT_10, 62, 76, RT_12, "SmartHome");
    fit("Dimmer", RT_14, RT_10, 35, 74, RT_10, "Dimmer");
    fit("PC Mute", RT_20, RT_10, 50, 76, RT_20, "PC\nMute");     /* between words it may be */
    fit("Living Room Light", RT_20, RT_10, 76, 76, RT_20, "Living\nRoom\nLight");
    fit("a b c", RT_20, RT_10, 30, 76, RT_20, "a b\nc");
    fit("NOT PAIRED", RT_14, RT_10, 76, 76, RT_14, "NOT PAIRED");
    fit("Big", RT_28, RT_10, 76, 76, RT_28, "Big");
    /* line breaks of the user, spaces, nothing at all */
    fit("a\nb", RT_20, RT_10, 76, 76, RT_20, "a\nb");
    fit("  a   b ", RT_20, RT_10, 76, 76, RT_20, "a   b");
    fit("a \n b\n", RT_20, RT_10, 76, 76, RT_20, "a\nb");
    fit("", RT_20, RT_10, 76, 76, RT_20, "");
    fit("   ", RT_20, RT_10, 76, 76, RT_20, "");
    /* not whole: smaller, down to `min`; there it is cut, and the last line is as full as it can be */
    fit("Kitchen ceiling light", RT_14, RT_10, 49, 36, RT_10, "Kitchen\nceiling\nlight");
    fit("Kitchen ceiling light", RT_20, RT_12, 49, 36, RT_12, "Kitchen\nceili...");
    fit("Kitchen ceiling light", RT_14, RT_14, 49, 36, RT_14, "Kitchen\nceil...");
    fit("Night Walk Home", RT_14, RT_14, 40, 16, RT_14, "Ni...");
    fit("Night Walk Home", RT_14, RT_14, 77, 16, RT_14, "Night Wa...");
    fit("aa bb cc dd ee", RT_14, RT_14, 45, 16, RT_14, "aa...");     /* no space before the dots */
    fit("a\nb\nc", RT_14, RT_10, 76, 24, RT_10, "a\nb...");
    fit("a\nb \n ", RT_14, RT_10, 76, 32, RT_14, "a\nb");         /* nothing follows: no dots */
    fit("a\nb\n\n", RT_14, RT_10, 76, 24, RT_10, "a\nb");
    fit("曲 曲曲曲 曲曲", RT_14, RT_14, 49, 32, RT_14, "曲 曲曲\n曲 曲曲"); /* whole rather than cut */
    /* a word that is too wide at every size */
    fit("Unbelievable", RT_14, RT_12, 46, 36, RT_12, "Unbe...");
    fit("Unbelievable", RT_20, RT_10, 46, 74, RT_10, "Unbeli...");
    fit("Unbelievable day", RT_14, RT_14, 46, 36, RT_14, "Unb...\nday");
    fit("W", RT_14, RT_10, 3, 36, RT_10, "...");
    /* a start below `min` is kept */
    fit("Unbelievable", RT_12, RT_14, 40, 36, RT_12, "Unb...");
    /* Japanese has no spaces: smaller to stay on one line down to 14 px, then broken between characters, but not before 、 or ー */
    fit("照明", RT_20, RT_10, 76, 76, RT_20, "照明");
    fit("リビング", RT_20, RT_10, 76, 76, RT_18, "リビング");
    fit("リビングの照明", RT_20, RT_10, 76, 76, RT_14, "リビングの\n照明");
    fit("あいうえお、か", RT_20, RT_10, 76, 76, RT_14, "あいうえ\nお、か");
    fit("サーバールーム", RT_14, RT_10, 28, 76, RT_14, "サー\nバー\nルー\nム");
    fit("PC照明", RT_14, RT_10, 28, 76, RT_14, "PC照\n明");
    fit("曲曲曲曲曲曲曲曲", RT_14, RT_14, 46, 34, RT_14, "曲曲曲\n曲...");
    /* a name keeps its size, whatever it is */
    fit("Speaker", RT_20, RT_SIZES, 70, 76, RT_20, "Speaker");
    fit("Speaker", RT_20, RT_SIZES, 69, 76, RT_20, "Speak\ner");   /* not one character alone in the last line */
    fit("Smart Home", RT_20, RT_SIZES, 76, 76, RT_20, "Smart\nHome");
    fit("SmartHome Light", RT_20, RT_SIZES, 76, 76, RT_20, "SmartHo\nme\nLight");   /* only the word that is too wide is broken */
    fit("My SmartHome", RT_20, RT_SIZES, 76, 76, RT_20, "My\nSmartHo\nme");
    fit("Living Room Light", RT_14, RT_SIZES, 63, 32, RT_14, "Living Ro\nom Light");   /* any word, when it is whole that way */
    fit("Living Room Lights!", RT_14, RT_SIZES, 63, 32, RT_14, "Living\nRoom L...");   /* and not when it is not */
    fit("abc", RT_20, RT_SIZES, 20, 76, RT_20, "ab\nc");   /* a head of one character would not be better */
    fit("abcd", RT_20, RT_SIZES, 30, 76, RT_20, "ab\ncd");
    fit("ab", RT_20, RT_SIZES, 10, 76, RT_20, "a\nb");
    fit("abcdefg", RT_20, RT_SIZES, 30, 44, RT_20, "abc\n...");
    fit("W", RT_20, RT_SIZES, 3, 76, RT_20, "...");   /* not even one character */
    fit("あいう、えお", RT_14, RT_SIZES, 46, 32, RT_14, "あいう\n、えお");   /* the comma starts a line, as nothing else shows it all */
    fit("スーパーマーケット", RT_20, RT_SIZES, 76, 72, RT_20, "スーパ\nーマー\nケット");
    fit("ボリューム", RT_14, RT_SIZES, 46, 32, RT_14, "ボリュ\nーム");
    fit("aあい、", RT_14, RT_SIZES, 30, 32, RT_14, "aあ\nい、");
    fit("ab cdあ、", RT_14, RT_SIZES, 36, 32, RT_14, "ab cd\nあ、");
    fit("ァァァァ", RT_20, RT_SIZES, 40, 76, RT_20, "ァァ\nァァ");
    fit("a b c d", RT_28, RT_SIZES, 40, 60, RT_28, "a\n...");
    fit("リビングの照明", RT_20, RT_SIZES, 76, 76, RT_20, "リビン\nグの照\n明");   /* whole, with breaks between characters */
    fit("リビングの照明とテレビ", RT_20, RT_SIZES, 76, 76, RT_20, "リビン\nグの照\n明と...");
    fit("Unbelievable", RT_10, RT_SIZES, 46, 74, RT_10, "Unbelieva\nble");
    fit("Unbelievable", RT_10, RT_SIZES, 46, 12, RT_10, "Unbeli...");
    /* whole: the same breaks */
    CHECK(rt_whole("SmartHome Light", RT_20, 76, 76, &fonts) && !rt_whole("SmartHome Light", RT_20, 76, 60, &fonts), "a wide word");
    CHECK(rt_whole("Living Room Light", RT_14, 63, 32, &fonts) && !rt_whole("Living Room Lights!", RT_14, 63, 32, &fonts), "any word");
    CHECK(rt_whole("Jazz", RT_14, 46, 16, &fonts) && rt_whole("Living Room", RT_14, 46, 32, &fonts) && !rt_whole("Living Room", RT_14, 46, 16, &fonts), "lines");
    CHECK(rt_whole("", RT_14, 46, 16, &fonts) && !rt_whole("W", RT_14, 3, 76, &fonts) && !rt_whole("W", RT_14, 46, 3, &fonts), "no room");
    /* bytes that are not UTF-8 end the text neither early nor late */
    fit("a\xE3\x81", RT_14, RT_10, 76, 76, RT_14, "a\xE3\x81");
    fit("\xFF\xFE", RT_14, RT_10, 76, 76, RT_14, "\xFF\xFE");
    /* sizes that do not exist, a box lower than a line */
    fit("ab", 99, RT_10, 76, 76, RT_28, "ab");
    fit("ab", -1, RT_10, 76, 76, RT_10, "ab");
    fit("ab cd", RT_14, RT_10, 16, 3, RT_10, "...");

    /* the output buffer is never overrun, however long the text is */
    static const rt_fonts_t f = { fw, fh, NULL };
    char longw[300], out[8];
    int lines;
    memset(longw, 'x', sizeof(longw) - 1);
    longw[sizeof(longw) - 1] = 0;
    longw[150] = ' ';
    memset(out, 'z', sizeof(out));
    rt_fit(longw, RT_28, RT_10, 76, 76, &f, out, 7, &lines);
    CHECK(strlen(out) < 7 && out[7] == 'z' && lines == 2, "long text: '%s', %d lines", out, lines);
}

static void san(const char *in, const char *want, int want_dropped, rt_glyph_fn f)
{
    char o[64];
    int d = -1;
    rt_sanitize(o, sizeof(o), in, f, NULL, &d);
    CHECK(!strcmp(o, want), "sanitize(\"%s\") = \"%s\", want \"%s\"", in, o, want);
    CHECK(d == want_dropped, "sanitize(\"%s\") dropped %d, want %d", in, d, want_dropped);
}

/* REQ-0058: a long name in motion */
static void test_run(void)
{
    static const rt_fonts_t f = { fw, fh, NULL };
    CHECK(rt_whole("Jazz", RT_14, 46, 16, &f), "fits in one line");
    CHECK(rt_whole("Living Room", RT_14, 46, 32, &f), "fits in two lines");
    CHECK(!rt_whole("Living Room", RT_14, 46, 16, &f), "not in one");
    CHECK(!rt_whole("Discover Weekly", RT_14, 46, 32, &f), "a word that is too wide is not whole");
    CHECK(rt_whole("日本語の", RT_14, 46, 32, &f) && !rt_whole("日本語の長い曲名", RT_14, 46, 32, &f), "Japanese breaks anywhere");
    CHECK(rt_whole("リビングの照明", RT_20, 76, 76, &f) && !rt_whole("リビングの照明とテレビ", RT_20, 76, 76, &f), "also when it is large, like rt_fit() for a name");
    char big[400];
    memset(big, 'i', sizeof(big) - 1);
    big[sizeof(big) - 1] = 0;
    CHECK(!rt_whole(big, RT_14, 46, 32, &f), "longer than any line");

    const int over = 100;   /* 1.5 s at the start, 2 s on its way, 1 s at the end */
    CHECK(rt_run_ms(over) == 4500 && rt_run_ms(0) == 2500, "%u", (unsigned)rt_run_ms(over));
    CHECK(rt_run_offset(0, over) == 0 && rt_run_offset(1499, over) == 0, "rests at the start");
    CHECK(rt_run_offset(1520, over) == 1 && rt_run_offset(2500, over) == 50, "moves 50 px a second");
    CHECK(rt_run_offset(3500, over) == over && rt_run_offset(4499, over) == over, "the end is shown and rests");
    CHECK(rt_run_offset(4500, over) == 0 && rt_run_offset(4500 + 2500, over) == 50, "starts over");
    /* operated before it appeared: once; again on the way: the round goes on; in the second round: that one too */
    CHECK(!rt_run_ended(0, 0, over) && !rt_run_ended(4499, 0, over) && rt_run_ended(4500, 0, over), "one round");
    CHECK(!rt_run_ended(4499, 4400, over) && rt_run_ended(4500, 4400, over), "still the first");
    CHECK(!rt_run_ended(4500, 4500, over) && !rt_run_ended(8999, 6000, over) && rt_run_ended(9000, 6000, over), "the second");
    CHECK(rt_run_ended(2500, 0, 0), "nothing to move");
    CHECK(rt_run_offset(2500, 0) == 0 && rt_run_offset(2500, -5) == 0, "nothing to move");
    /* the user made it appear: 0.3 s at the start, only the first time */
    const uint32_t ahead = rt_run_ahead(true, over);
    CHECK(rt_run_ahead(false, over) == 0, "a name that is always there rests as long as in every round");
    CHECK(rt_run_ahead(true, 0) == 0 && rt_run_ahead(true, -3) == 0, "nothing to move: shown as long as ever");
    CHECK(rt_run_offset(ahead + 299, over) == 0 && rt_run_offset(ahead + 320, over) == 1, "moves on soon");
    CHECK(!rt_run_ended(4499, ahead, over) && rt_run_ended(4500, ahead, over), "touched when it appeared: once");
    CHECK(rt_run_ms(over) - ahead == 3300, "the first round is shorter, the next one is not");
    int last = 0, step = 0;
    for (uint32_t t = 0; t < rt_run_ms(over); t += 40) {   /* a frame of the UI task */
        const int o = rt_run_offset(t, over);
        CHECK(o >= last && o <= over, "%d after %d", o, last);
        step = o - last > step ? o - last : step;
        last = o;
    }
    CHECK(last == over && step == 2, "steps of %d px, ends at %d", step, last);
}

int main(void)
{
    test_run();
    test_fit();
    test_service();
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
    char longw[200];
    memset(longw, 'x', 150);
    longw[150] = 0;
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

    /* REQ-0042: the state_mark in the place of the dot */
    CHECK(rt_is_mark("1") && rt_is_mark("2x") && rt_is_mark("%"), "a mark");
    CHECK(!rt_is_mark("") && !rt_is_mark("60%") && !rt_is_mark("Playing") && !rt_is_mark(" ") && !rt_is_mark("1 ") && !rt_is_mark("\n") && !rt_is_mark("\x7f"), "no mark");
    CHECK(!rt_is_mark("\xE5\x85\xA5") && !rt_is_mark("\xC2\xB0"), "only ASCII has room");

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
