#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Pure text helpers of the side-screen / key label renderer (no LVGL, no ESP-IDF; host tested).
 */

/** Does the font in use (including its fallback chain) have a glyph for this code point? */
typedef bool (*rt_glyph_fn)(void *ctx, uint32_t cp);

/**
 * Copy src to dst (cap bytes) replacing what the font cannot draw so no tofu box appears:
 *  - code points without a glyph are dropped (counted in *dropped, may be NULL); U+2026 becomes "..." and U+3000 / fullwidth
 *    ASCII (U+FF01..FF5E) become their ASCII form when those are not drawable themselves;
 *  - control characters other than '\n' and invalid UTF-8 are dropped; runs of spaces collapse; every line is trimmed;
 *  - a line that had text but nothing drawable becomes "~" (so a Japanese-only title still shows something).
 * '\n' separates lines and is kept. has == NULL: everything is drawable. Always NUL-terminates; returns the length.
 */
size_t rt_sanitize(char *dst, size_t cap, const char *src, rt_glyph_fn has, void *ctx, int *dropped);

/* Font sizes of the labels, smallest first: index into the pixel sizes 10, 12, 14, 16, 18, 20, 28 (rt_px). 14, 20 and 28 are what
 * "small", "medium" and "large" stand for; the others are only used to make a text fit. */
enum { RT_10, RT_12, RT_14, RT_16, RT_18, RT_20, RT_28, RT_SIZES };
extern const uint8_t rt_px[RT_SIZES];

/** The fonts: pixel width of one line of text, and the line height, at one of the sizes above. */
typedef struct {
    int (*width)(void *ctx, int size, const char *s);
    int (*line_h)(void *ctx, int size);
    void *ctx;
} rt_fonts_t;

/**
 * REQ-0056: lay `text` out inside w x h px, broken between words ('\n' and spaces) and, where that is not enough, between Japanese characters.
 * Words of the device itself: at the largest size <= start at which they are whole (from RT_14 down also with breaks between Japanese
 * characters). At `min` what still does not fit is replaced by "...": the end of a word that is too wide, or of the last line.
 * A name (min = RT_SIZES) keeps its size and is broken inside a word instead: first only in words that are wider than a line, then, if it is
 * whole that way, in any word. What still does not fit is replaced by "...", at the end of the last line.
 * Writes the lines to out (cap bytes, separated by '\n', never wider than w) and their number to *lines (0 for an empty text).
 * Returns the size. The Web UI does the same: labelFit() in components/webui/www/index.html.
 */
int rt_fit(const char *text, int start, int min, int w, int h, const rt_fonts_t *f, char *out, size_t cap, int *lines);

/*
 * REQ-0058: a name that does not fit moves to the left until its end was visible, then starts over: RT_RUN_HOLD_MS at its start,
 * RT_RUN_PX_S, RT_RUN_END_MS at its end. over: by how many px it is wider than its place. A name that appears because the user operates its
 * key or knob rests only RT_RUN_HOLD_OP_MS the first time: they are looking already.
 */
#define RT_RUN_HOLD_MS 1500
#define RT_RUN_HOLD_OP_MS 300
#define RT_RUN_AHEAD_OP_MS (RT_RUN_HOLD_MS - RT_RUN_HOLD_OP_MS)   /* such a name counts as shown for this long when it appears */
#define RT_RUN_PX_S 50
#define RT_RUN_END_MS 1000
/** Time until it was shown from start to end once. */
uint32_t rt_run_ms(int over);
/** How long a name counts as shown already when it appears. quick: because the user operates its key or knob. */
uint32_t rt_run_ahead(bool quick, int over);
/** How far it has moved (0..over) `ms` after it appeared. */
int rt_run_offset(uint32_t ms, int over);
/** A name that moves only while the user operates its key or knob: was it shown to its end since then? Both times count from its appearance:
 *  now, and the last time of the user (0 if that was before). */
bool rt_run_ended(uint32_t ms, uint32_t op_ms, int over);

/**
 * Is all of the name `text` visible inside w x h px at this size, with the breaks that rt_fit() makes?
 */
bool rt_whole(const char *text, int size, int w, int h, const rt_fonts_t *f);

/**
 * "1:23/3:45" or "Prev/Next" that is wider than w px at RT_14, with a line break after the first "/" (in buf); otherwise text itself. For the
 * narrow side screens, where such a text would get very small to stay on one line.
 */
const char *rt_break_slash(const char *text, int w, const rt_fonts_t *f, char *buf, size_t cap);

/** true when the line is non-empty and made only of symbol glyphs (private-use U+E000..F8FF, e.g. LV_SYMBOL_*) and spaces. */
bool rt_is_symbol_line(const char *s);

/** `text` without its first line if that is a symbol line (a service dial sends "symbol\ntext"); *had_symbol (may be NULL) tells. */
const char *rt_skip_symbol_line(const char *text, bool *had_symbol);

/** REQ-0042: may `text` stand in the place of the dot of an on/off key? Only 1 or 2 printable ASCII characters have room there. */
bool rt_is_mark(const char *text);

/** Black (true) or white text on this background? By the perceived brightness of the colour. */
bool rt_dark_text_on(uint8_t r, uint8_t g, uint8_t b);

/** Length of the first line (up to '\n' or the end). */
size_t rt_first_line_len(const char *s);

#ifdef __cplusplus
}
#endif
