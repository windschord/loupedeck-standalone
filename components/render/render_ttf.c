#include <stdbool.h>
#include <string.h>
#include "render_ttf.h"

/* Everything below mirrors what LVGL 9.2.2's stb_truetype_htcw.h indexes with offsets taken from the
 * file (InitFont, FindGlyphIndex, GetGlyfOffset, GetGlyphHMetrics, GetFontVMetrics).
 * Glyph outline data itself (glyf contents) is NOT parsed here; see the header for the residual risk. */

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

typedef struct {
    const uint8_t *p;
    size_t len;
    bool found;
} tbl_t;

static tbl_t find_tbl(const uint8_t *d, size_t n, const char *tag)
{
    tbl_t t = { NULL, 0, false };
    for (size_t i = 0; i < n; i++) {
        const uint8_t *r = d + 12 + 16 * i;
        if (memcmp(r, tag, 4) == 0) { /* stb_truetype uses the first record with a given tag */
            t.p = d + be32(r + 8);
            t.len = be32(r + 12);
            t.found = true;
            break;
        }
    }
    return t;
}

/* Kerning is not used: take its tables out of the directory, so that LVGL finds none. */
static void drop_kerning(uint8_t *d, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t *r = d + 12 + 16 * i;
        if (memcmp(r, "GPOS", 4) == 0 || memcmp(r, "kern", 4) == 0) {
            memset(r, 0, 4);
        }
    }
}

/* Verify every glyph id reachable through one cmap subtable is < numGlyphs and every index stb computes
 * stays inside the subtable (sub, len). */
static const char *check_subtable(const uint8_t *s, size_t len, uint32_t num_glyphs)
{
    if (len < 6) {
        return "cmap subtable too short";
    }
    unsigned fmt = be16(s);
    if (fmt == 0) {
        /* stb reads s[6 + cp] for cp < declared_length - 6 */
        if (len < 6) {
            return "cmap format 0 too short";
        }
        for (size_t i = 6; i < len; i++) {
            if (s[i] >= num_glyphs) {
                return "cmap glyph id out of range";
            }
        }
        return NULL;
    }
    if (fmt == 6) {
        if (len < 10) {
            return "cmap format 6 too short";
        }
        size_t count = be16(s + 8);
        if (10 + 2 * count > len) {
            return "cmap format 6 entries exceed subtable";
        }
        for (size_t i = 0; i < count; i++) {
            if (be16(s + 10 + 2 * i) >= num_glyphs) {
                return "cmap glyph id out of range";
            }
        }
        return NULL;
    }
    if (fmt == 4) {
        if (len < 16) {
            return "cmap format 4 too short";
        }
        size_t x2 = be16(s + 6);
        if ((x2 & 1) || x2 < 2) {
            return "cmap format 4 bad segCountX2";
        }
        size_t seg = x2 / 2;
        if (16 + 8 * seg > len) {
            return "cmap format 4 arrays exceed subtable";
        }
        /* stb drives its binary search from these header fields: require the canonical values */
        unsigned es = 0;
        while (((size_t)2 << es) <= seg) {
            es++;
        }
        size_t sr = (size_t)2 << es; /* 2 * 2^floor(log2(seg)) */
        if (be16(s + 8) != sr || be16(s + 10) != es || be16(s + 12) != x2 - sr) {
            return "cmap format 4 search fields inconsistent";
        }
        const uint8_t *endc = s + 14, *startc = s + 16 + x2, *delta = startc + x2, *ro = delta + x2;
        for (size_t i = 0; i < seg; i++) {
            uint32_t e = be16(endc + 2 * i), st = be16(startc + 2 * i);
            uint32_t off = be16(ro + 2 * i);
            uint32_t dl = be16(delta + 2 * i);
            for (uint32_t c = st; c <= e; c++) {
                uint32_t g;
                if (off == 0) {
                    g = (c + dl) & 0xffffu;
                } else {
                    size_t pos = (size_t)(ro + 2 * i - s) + off + 2 * (size_t)(c - st);
                    if (pos + 2 > len) {
                        return "cmap format 4 glyphIdArray exceeds subtable";
                    }
                    g = be16(s + pos);
                }
                if (g >= num_glyphs) {
                    return "cmap glyph id out of range";
                }
            }
        }
        return NULL;
    }
    if (fmt == 12) {
        if (len < 16) {
            return "cmap format 12 too short";
        }
        uint64_t ng = be32(s + 12);
        if (16 + 12 * ng > len) {
            return "cmap format 12 groups exceed subtable";
        }
        for (uint64_t i = 0; i < ng; i++) {
            const uint8_t *g = s + 16 + 12 * i;
            uint64_t st = be32(g), e = be32(g + 4), sg = be32(g + 8);
            if (st <= e && sg + (e - st) >= num_glyphs) {
                return "cmap glyph id out of range";
            }
        }
        return NULL;
    }
    return "unsupported cmap format (need 0, 4, 6 or 12)";
}

/* REQ-0013: accept only structurally valid TrueType fonts */
const char *render_ttf_check(uint8_t *d, size_t size)
{
    if (!d || size < 12) {
        return "too small for an sfnt header";
    }
    uint32_t ver = be32(d);
    if (ver == 0x4F54544Fu /* 'OTTO' */) {
        return "OpenType-CFF fonts are not supported (TrueType outlines only)";
    }
    if (ver != 0x00010000u && ver != 0x74727565u /* 'true' */) {
        return "unknown sfnt version";
    }
    size_t n = be16(d + 4);
    if (n == 0 || n > (size - 12) / 16) {
        return "table directory exceeds file";
    }
    for (size_t i = 0; i < n; i++) {
        const uint8_t *r = d + 12 + 16 * i;
        size_t off = be32(r + 8), len = be32(r + 12);
        if (off > size || len > size - off) {
            return "table extends past end of file";
        }
    }
    const tbl_t gpos = find_tbl(d, n, "GPOS");
    drop_kerning(d, n);   /* before the checks: they must see the bytes that LVGL gets, also when a table lies over the directory */
    if (find_tbl(d, n, "CFF ").found || find_tbl(d, n, "CFF2").found) {
        return "OpenType-CFF fonts are not supported (TrueType outlines only)";
    }
    tbl_t cmap = find_tbl(d, n, "cmap"), head = find_tbl(d, n, "head"), hhea = find_tbl(d, n, "hhea");
    tbl_t hmtx = find_tbl(d, n, "hmtx"), maxp = find_tbl(d, n, "maxp"), loca = find_tbl(d, n, "loca");
    tbl_t glyf = find_tbl(d, n, "glyf");
    if (!cmap.found || !head.found || !hhea.found || !hmtx.found || !maxp.found) {
        return "required table missing (cmap/head/hhea/hmtx/maxp)";
    }
    if (!glyf.found || !loca.found) {
        return "no TrueType outlines (glyf+loca)";
    }
    if (head.len < 54 || hhea.len < 36 || maxp.len < 6 || cmap.len < 4) {
        return "required table too short";
    }

    uint32_t num_glyphs = be16(maxp.p + 4);
    if (num_glyphs == 0) {
        return "font has no glyphs";
    }

    /* head / loca / glyf */
    unsigned loc_fmt = be16(head.p + 50);
    if (loc_fmt > 1) {
        return "unknown indexToLocFormat";
    }
    size_t esz = loc_fmt ? 4 : 2;
    if (loca.len / esz < (size_t)num_glyphs + 1) {
        return "loca too short for numGlyphs";
    }
    uint64_t prev = 0;
    for (size_t i = 0; i <= num_glyphs; i++) {
        uint64_t o = loc_fmt ? be32(loca.p + 4 * i) : (uint64_t)be16(loca.p + 2 * i) * 2;
        if (o < prev) {
            return "loca offsets not monotonic";
        }
        if (o > glyf.len) {
            return "loca offset beyond glyf";
        }
        if (i > 0 && o > prev && o - prev < 10) {
            return "glyph record shorter than its header";
        }
        prev = o;
    }

    /* hhea / hmtx */
    size_t nhm = be16(hhea.p + 34);
    if (nhm == 0 || nhm > num_glyphs) {
        return "numberOfHMetrics out of range";
    }
    if (hmtx.len < 4 * nhm + 2 * ((size_t)num_glyphs - nhm)) {
        return "hmtx too short";
    }

    /* cmap: header, every encoding record, then the subtable stb will pick (the last matching record) */
    size_t nt = be16(cmap.p + 2);
    if (4 + 8 * nt > cmap.len) {
        return "cmap encoding records exceed table";
    }
    const uint8_t *chosen = NULL;
    size_t chosen_len = 0;
    for (size_t i = 0; i < nt; i++) {
        const uint8_t *rec = cmap.p + 4 + 8 * i;
        unsigned plat = be16(rec), enc = be16(rec + 2);
        size_t off = be32(rec + 4);
        if (off > cmap.len || cmap.len - off < 4) {
            return "cmap subtable offset out of range";
        }
        bool pick = plat == 0 || (plat == 3 && (enc == 1 || enc == 10));
        if (pick) {
            chosen = cmap.p + off;
            chosen_len = cmap.len - off;
        }
    }
    if (!chosen) {
        return "no Unicode cmap subtable";
    }
    unsigned fmt = be16(chosen);
    size_t declared = (fmt == 12) ? (chosen_len >= 8 ? be32(chosen + 4) : 0) : be16(chosen + 2);
    if (declared < 6 || declared > chosen_len) {
        return "cmap subtable length out of range";
    }
    const char *bad = check_subtable(chosen, declared, num_glyphs);
    if (bad) {
        return bad;
    }

    /* GPOS: LVGL no longer gets it, but a broken one still means a broken file (REQ-0013) */
    if (gpos.found) {
        if (gpos.len < 10) {
            return "GPOS too short";
        }
        size_t lo = be16(gpos.p + 8);
        if (lo + 2 > gpos.len) {
            return "GPOS lookup list out of range";
        }
        size_t cnt = be16(gpos.p + lo);
        if (lo + 2 + 2 * cnt > gpos.len) {
            return "GPOS lookup offsets out of range";
        }
        for (size_t i = 0; i < cnt; i++) {
            size_t t = lo + be16(gpos.p + lo + 2 + 2 * i);
            if (t + 2 > gpos.len) {
                return "GPOS lookup out of range";
            }
        }
    }
    return NULL;
}
