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
/** Pixel width of one single-line string in the font/size selected by the caller. */
typedef int (*rt_width_fn)(void *ctx, const char *s);

/**
 * Copy src to dst (cap bytes) replacing what the font cannot draw so no tofu box appears:
 *  - code points without a glyph are dropped (counted in *dropped, may be NULL); U+2026 becomes "..." and U+3000 / fullwidth
 *    ASCII (U+FF01..FF5E) become their ASCII form when those are not drawable themselves;
 *  - control characters other than '\n' and invalid UTF-8 are dropped; runs of spaces collapse; every line is trimmed;
 *  - a line that had text but nothing drawable becomes "~" (so a Japanese-only title still shows something).
 * '\n' separates lines and is kept. has == NULL: everything is drawable. Always NUL-terminates; returns the length.
 */
size_t rt_sanitize(char *dst, size_t cap, const char *src, rt_glyph_fn has, void *ctx, int *dropped);

/** true when every word (separated by space or newline) is at most max_w px wide with the given width function. */
bool rt_words_fit(const char *text, int max_w, rt_width_fn width, void *ctx);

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
