#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Structural sanity check of an sfnt (TrueType / OpenType-CFF) image before it is handed to
 * stb_truetype, which trusts every offset and does no bounds checking. Pure C, no ESP-IDF deps.
 *
 * Verifies: size >= 12, known sfnt version, numTables fits the directory inside the buffer, every
 * table record satisfies offset+length <= size (overflow-safe), the tables stb_truetype needs
 * (cmap, head, hhea, hmtx and glyf+loca or 'CFF ') exist and are large enough for the fields it reads.
 *
 * Returns NULL when acceptable, otherwise a static human-readable reason.
 */
const char *render_ttf_check(const uint8_t *d, size_t size);

#ifdef __cplusplus
}
#endif
