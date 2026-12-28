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
 * REQ-0056: lay `text` out inside w x h px: the largest size <= start at which it is whole, broken only between words ('\n' and spaces;
 * between Japanese characters from RT_14 down). At `min` (or a smaller start) what still does not fit is replaced by "...": the end of a
 * word that is too wide, or of the last line.
 * Writes the lines to out (cap bytes, separated by '\n', never wider than w) and their number to *lines (0 for an empty text).
 * Returns the size. The Web UI does the same: labelFit() in components/webui/www/index.html.
 */
int rt_fit(const char *text, int start, int min, int w, int h, const rt_fonts_t *f, char *out, size_t cap, int *lines);

/** `min` of rt_fit() for the text of a service (a title of any length): RT_12 with Japanese, which is hard to read when smaller, else RT_10. */
int rt_service_min(const char *text);

/**
 * "1:23/3:45" or "Prev/Next" that is wider than w px at RT_14, with a line break after the first "/" (in buf); otherwise text itself. For the
 * narrow side screens, where such a text would get very small to stay on one line.
 */
const char *rt_break_slash(const char *text, int w, const rt_fonts_t *f, char *buf, size_t cap);

/** true when the line is non-empty and made only of symbol glyphs (private-use U+E000..F8FF, e.g. LV_SYMBOL_*) and spaces. */
bool rt_is_symbol_line(const char *s);

/** `text` without its first line if that is a symbol line (a service dial sends "symbol\ntext"); *had_symbol (may be NULL) tells. */
const char *rt_skip_symbol_line(const char *text, bool *had_symbol);

/** Black (true) or white text on this background? By the perceived brightness of the colour. */
bool rt_dark_text_on(uint8_t r, uint8_t g, uint8_t b);

/** Length of the first line (up to '\n' or the end). */
size_t rt_first_line_len(const char *s);

#ifdef __cplusplus
}
#endif
