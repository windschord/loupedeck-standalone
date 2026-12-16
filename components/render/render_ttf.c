#include <stdbool.h>
#include <string.h>
#include "render_ttf.h"

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

const char *render_ttf_check(const uint8_t *d, size_t size)
{
    if (!d || size < 12) {
        return "too small for an sfnt header";
    }
    uint32_t ver = be32(d);
    if (ver != 0x00010000u && ver != 0x74727565u /* 'true' */ && ver != 0x4F54544Fu /* 'OTTO' */) {
        return "unknown sfnt version";
    }
    size_t n = be16(d + 4);
    if (n == 0 || n > (size - 12) / 16) {
        return "table directory exceeds file";
    }
    static const char *const need[] = { "cmap", "head", "hhea", "hmtx" };
    static const size_t need_min[] = { 4, 54, 36, 0 }; /* fields stb_truetype reads: cmap header, head+50, hhea+34 */
    bool have_need[4] = { false, false, false, false };
    bool have_glyf = false, have_loca = false, have_cff = false;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *r = d + 12 + 16 * i;
        size_t off = be32(r + 8), len = be32(r + 12);
        if (off > size || len > size - off) {
            return "table extends past end of file";
        }
        for (size_t t = 0; t < 4; t++) {
            if (memcmp(r, need[t], 4) == 0) {
                if (len < need_min[t]) {
                    return "required table too short";
                }
                have_need[t] = true;
            }
        }
        if (memcmp(r, "glyf", 4) == 0) {
            have_glyf = true;
        } else if (memcmp(r, "loca", 4) == 0) {
            have_loca = true;
        } else if (memcmp(r, "CFF ", 4) == 0) {
            have_cff = true;
            if (len < 4) {
                return "required table too short";
            }
        }
    }
    for (size_t t = 0; t < 4; t++) {
        if (!have_need[t]) {
            return "required table missing (cmap/head/hhea/hmtx)";
        }
    }
    if (!have_cff && !(have_glyf && have_loca)) {
        return "no glyph outlines (glyf+loca or CFF)";
    }
    return NULL;
}
