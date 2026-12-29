#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Bounds validation of a TrueType (glyf outlines) sfnt image before it is handed to LVGL tiny_ttf /
 * stb_truetype, which trusts every offset and does no bounds checking. Pure C, no ESP-IDF deps.
 *
 * Accepts only if everything stb_truetype indexes through file-supplied offsets is in bounds:
 * sfnt directory and every table record; cmap header, all encoding records and the Unicode subtable
 * stb will choose (formats 0/4/6/12 only, with their internal counts and glyphIdArray reach; every
 * reachable glyph id < numGlyphs); maxp numGlyphs; head indexToLocFormat in {0,1}; loca size,
 * monotonic offsets <= glyf length; hhea numberOfHMetrics <= numGlyphs and hmtx size.
 * A broken GPOS lookup list header is refused too. OpenType-CFF ('OTTO', CFF/CFF2) is rejected: TrueType outlines only.
 *
 * Residual risk: the contents of individual glyf records (contour counts, flags, coordinates) are not
 * parsed, so a hostile font can still make stb_truetype read out of bounds while rasterising. Only
 * upload fonts you trust.
 *
 * Changes the image in memory: the renderer uses no kerning, so its tables (GPOS, kern) are taken out of the
 * directory. Hand exactly these bytes to LVGL, not a fresh copy of the file.
 *
 * Returns NULL when acceptable, otherwise a static human-readable reason.
 */
const char *render_ttf_check(uint8_t *d, size_t size);

#ifdef __cplusplus
}
#endif
