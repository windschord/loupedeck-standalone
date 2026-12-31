#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "render_ttf.h"

static int fails;
#define EXPECT(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); fails++; } } while (0)

static void w16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void w32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

/* Minimal valid TrueType: 4 glyphs, loca format 0, cmap with one (3,1) format-4 subtable mapping
 * U+0041..U+0042 -> glyphs 1..2 via idDelta plus U+0043 via glyphIdArray, hmtx with 2 long metrics. */
enum { NG = 4, NHM = 2 };
static struct {
    uint8_t b[2048];
    size_t size;
    size_t o_cmap, o_head, o_hhea, o_hmtx, o_maxp, o_loca, o_glyf, o_sub;
} F;

static void add_dir(uint8_t *b, int i, const char *tag, size_t off, size_t len)
{
    memcpy(b + 12 + 16 * i, tag, 4);
    w32(b + 12 + 16 * i + 8, (uint32_t)off);
    w32(b + 12 + 16 * i + 12, (uint32_t)len);
}

static void build(void)
{
    memset(&F, 0, sizeof(F));
    uint8_t *b = F.b;
    const int T = 7;
    w32(b, 0x00010000u);
    w16(b + 4, T);
    size_t off = 12 + 16 * T;
    size_t cmap_len = 4 + 8 + 16 + 8 * 2 + 2;
    F.o_cmap = off; off += cmap_len;
    F.o_head = off; off += 54;
    F.o_hhea = off; off += 36;
    size_t hmtx_len = 4 * NHM + 2 * (NG - NHM);
    F.o_hmtx = off; off += hmtx_len;
    F.o_maxp = off; off += 6;
    F.o_loca = off; off += 2 * (NG + 1);
    F.o_glyf = off; off += 40;
    F.size = off;
    add_dir(b, 0, "cmap", F.o_cmap, cmap_len);
    add_dir(b, 1, "head", F.o_head, 54);
    add_dir(b, 2, "hhea", F.o_hhea, 36);
    add_dir(b, 3, "hmtx", F.o_hmtx, hmtx_len);
    add_dir(b, 4, "maxp", F.o_maxp, 6);
    add_dir(b, 5, "loca", F.o_loca, 2 * (NG + 1));
    add_dir(b, 6, "glyf", F.o_glyf, 40);

    uint8_t *c = b + F.o_cmap;
    w16(c, 0); w16(c + 2, 1);                 /* version, numTables */
    w16(c + 4, 3); w16(c + 6, 1); w32(c + 8, 12); /* (3,1) -> subtable at 12 */
    F.o_sub = F.o_cmap + 12;
    uint8_t *s = c + 12;
    w16(s, 4); w16(s + 2, 16 + 8 * 2 + 2);    /* format, length (incl. one glyphIdArray entry) */
    w16(s + 6, 4);                            /* segCountX2 = 2 segments */
    w16(s + 8, 4); w16(s + 10, 1); w16(s + 12, 0); /* searchRange=2*2^1, entrySelector=1, rangeShift=4-4 */
    w16(s + 14, 0x42); w16(s + 16, 0x43);     /* endCount: seg0 ends U+42 (delta), seg1 ends U+43 (array) */
    w16(s + 18, 0);                           /* reservedPad */
    w16(s + 20, 0x41); w16(s + 22, 0x43);     /* startCount */
    w16(s + 24, (unsigned)(1 - 0x41) & 0xffff); w16(s + 26, 0); /* idDelta */
    w16(s + 28, 0); w16(s + 30, 2);           /* idRangeOffset: seg1 -> glyphIdArray right after (2 bytes ahead) */
    w16(s + 32, 3);                           /* glyphIdArray[0] = glyph 3 */

    w16(b + F.o_head + 50, 0);                /* indexToLocFormat short */
    w16(b + F.o_hhea + 34, NHM);
    w16(b + F.o_maxp + 4, NG);
    /* loca (halved offsets): glyph0 empty, glyph1 [0,20), glyph2 [20,40), glyph3 empty */
    w16(b + F.o_loca + 0, 0); w16(b + F.o_loca + 2, 0); w16(b + F.o_loca + 4, 10);
    w16(b + F.o_loca + 6, 20); w16(b + F.o_loca + 8, 20);
}

static uint8_t T[2048];
static void fresh(void) { memcpy(T, F.b, sizeof(T)); }

/* REQ-0013 */
int main(void)
{
    build();
    const size_t sz = F.size;
    EXPECT(render_ttf_check(F.b, sz) == NULL);               /* valid minimal TrueType */
    EXPECT(render_ttf_check(F.b, sz - 1) != NULL);           /* truncated */
    EXPECT(render_ttf_check(NULL, 100) != NULL);
    EXPECT(render_ttf_check(F.b, 11) != NULL);
    EXPECT(render_ttf_check(F.b, 0) != NULL);

    /* sfnt directory */
    fresh(); T[0] = 'X';                                     EXPECT(render_ttf_check(T, sz) != NULL);
    fresh(); w32(T, 0x4F54544Fu);                            EXPECT(render_ttf_check(T, sz) != NULL); /* OTTO */
    fresh(); w16(T + 4, 0xffff);                             EXPECT(render_ttf_check(T, sz) != NULL);
    fresh(); w16(T + 4, 0);                                  EXPECT(render_ttf_check(T, sz) != NULL);
    fresh(); w32(T + 12 + 8, (uint32_t)sz + 1);              EXPECT(render_ttf_check(T, sz) != NULL);
    fresh(); w32(T + 12 + 8, 0xfffffff8u); w32(T + 12 + 12, 0x10u); EXPECT(render_ttf_check(T, sz) != NULL);
    fresh(); w32(T + 12 + 12, 0xffffffffu);                  EXPECT(render_ttf_check(T, sz) != NULL);
    fresh(); memcpy(T + 12, "xmap", 4);                      EXPECT(render_ttf_check(T, sz) != NULL); /* cmap missing */
    fresh(); memcpy(T + 12 + 16 * 4, "xaxp", 4);             EXPECT(render_ttf_check(T, sz) != NULL); /* maxp missing */
    fresh(); memcpy(T + 12 + 16 * 6, "xlyf", 4);             EXPECT(render_ttf_check(T, sz) != NULL); /* glyf missing */
    fresh(); memcpy(T + 12 + 16 * 6, "CFF ", 4);             EXPECT(render_ttf_check(T, sz) != NULL); /* CFF */
    fresh(); w32(T + 12 + 16 * 1 + 12, 20);                  EXPECT(render_ttf_check(T, sz) != NULL); /* head short */
    memset(T, 0, sizeof(T)); T[1] = 1; T[5] = 255;           EXPECT(render_ttf_check(T, sizeof(T)) != NULL);

    /* maxp / head / loca / glyf */
    fresh(); w16(T + F.o_maxp + 4, 0);                       EXPECT(render_ttf_check(T, sz) != NULL); /* no glyphs */
    fresh(); w16(T + F.o_maxp + 4, 5);                       EXPECT(render_ttf_check(T, sz) != NULL); /* loca too short */
    fresh(); w16(T + F.o_head + 50, 2);                      EXPECT(render_ttf_check(T, sz) != NULL);
    fresh(); w16(T + F.o_head + 50, 1);                      EXPECT(render_ttf_check(T, sz) != NULL); /* loca too short for long fmt */
    fresh(); w16(T + F.o_loca + 6, 5);                       EXPECT(render_ttf_check(T, sz) != NULL); /* not monotonic */
    fresh(); w16(T + F.o_loca + 8, 21); w16(T + F.o_loca + 6, 21); EXPECT(render_ttf_check(T, sz) != NULL); /* > glyf (42 > 40) */
    fresh(); w16(T + F.o_loca + 4, 1);                       EXPECT(render_ttf_check(T, sz) != NULL); /* 2-byte glyph */

    /* hhea / hmtx */
    fresh(); w16(T + F.o_hhea + 34, NG + 1);                 EXPECT(render_ttf_check(T, sz) != NULL);
    fresh(); w16(T + F.o_hhea + 34, 0);                      EXPECT(render_ttf_check(T, sz) != NULL);
    fresh(); w32(T + 12 + 16 * 3 + 12, 11);                  EXPECT(render_ttf_check(T, sz) != NULL); /* hmtx short */

    /* cmap header / records */
    fresh(); w16(T + F.o_cmap + 2, 0xffff);                  EXPECT(render_ttf_check(T, sz) != NULL);
    fresh(); w16(T + F.o_cmap + 2, 0);                       EXPECT(render_ttf_check(T, sz) != NULL); /* no unicode subtable */
    fresh(); w32(T + F.o_cmap + 8, 0xffffffffu);             EXPECT(render_ttf_check(T, sz) != NULL);
    fresh(); w32(T + F.o_cmap + 8, 1000);                    EXPECT(render_ttf_check(T, sz) != NULL);
    fresh(); w16(T + F.o_cmap + 4, 1); w16(T + F.o_cmap + 6, 0); EXPECT(render_ttf_check(T, sz) != NULL); /* mac only */
    fresh(); w16(T + F.o_sub, 2);                            EXPECT(render_ttf_check(T, sz) != NULL); /* format 2 */
    fresh(); w16(T + F.o_sub, 14);                           EXPECT(render_ttf_check(T, sz) != NULL);
    fresh(); w16(T + F.o_sub + 2, 5000);                     EXPECT(render_ttf_check(T, sz) != NULL); /* length past cmap */

    /* format 4 internals */
    fresh(); w16(T + F.o_sub + 6, 5);                        EXPECT(render_ttf_check(T, sz) != NULL); /* odd segCountX2 */
    fresh(); w16(T + F.o_sub + 6, 0xfffe);                   EXPECT(render_ttf_check(T, sz) != NULL); /* arrays overflow */
    fresh(); w16(T + F.o_sub + 8, 8);                        EXPECT(render_ttf_check(T, sz) != NULL); /* searchRange */
    fresh(); w16(T + F.o_sub + 10, 5);                       EXPECT(render_ttf_check(T, sz) != NULL); /* entrySelector */
    fresh(); w16(T + F.o_sub + 12, 2);                       EXPECT(render_ttf_check(T, sz) != NULL); /* rangeShift */
    fresh(); w16(T + F.o_sub + 24, 0x1000);                  EXPECT(render_ttf_check(T, sz) != NULL); /* delta -> gid >= numGlyphs */
    fresh(); w16(T + F.o_sub + 30, 0x400);                   EXPECT(render_ttf_check(T, sz) != NULL); /* idRangeOffset past subtable */
    fresh(); w16(T + F.o_sub + 32, NG);                      EXPECT(render_ttf_check(T, sz) != NULL); /* array gid out of range */

    /* format 6 */
    fresh();
    w16(T + F.o_sub, 6); w16(T + F.o_sub + 2, 10 + 2 * 2);
    w16(T + F.o_sub + 6, 0x41); w16(T + F.o_sub + 8, 2); w16(T + F.o_sub + 10, 1); w16(T + F.o_sub + 12, 2);
    EXPECT(render_ttf_check(T, sz) == NULL);                 /* valid format 6 */
    w16(T + F.o_sub + 8, 3);                                 EXPECT(render_ttf_check(T, sz) != NULL); /* entryCount past length */
    w16(T + F.o_sub + 8, 2); w16(T + F.o_sub + 12, NG);      EXPECT(render_ttf_check(T, sz) != NULL); /* gid out of range */

    /* format 12 */
    fresh();
    w16(T + F.o_sub, 12); w16(T + F.o_sub + 2, 0); w32(T + F.o_sub + 4, 16 + 12); w32(T + F.o_sub + 8, 0);
    w32(T + F.o_sub + 12, 1); w32(T + F.o_sub + 16, 0x41); w32(T + F.o_sub + 20, 0x42); w32(T + F.o_sub + 24, 1);
    EXPECT(render_ttf_check(T, sz) == NULL);                 /* valid format 12 */
    w32(T + F.o_sub + 12, 3);                                EXPECT(render_ttf_check(T, sz) != NULL); /* numGroups past length */
    w32(T + F.o_sub + 12, 0xffffffffu);                      EXPECT(render_ttf_check(T, sz) != NULL);
    w32(T + F.o_sub + 12, 1); w32(T + F.o_sub + 24, 0xfffffffeu); EXPECT(render_ttf_check(T, sz) != NULL); /* glyph overflow */
    w32(T + F.o_sub + 24, 3);                                EXPECT(render_ttf_check(T, sz) != NULL); /* 3+1 >= NG */

    /* format 0 */
    fresh();
    w16(T + F.o_sub, 0); w16(T + F.o_sub + 2, 6 + 4);
    T[F.o_sub + 6] = 0; T[F.o_sub + 7] = 1; T[F.o_sub + 8] = 2; T[F.o_sub + 9] = 3;
    EXPECT(render_ttf_check(T, sz) == NULL);
    T[F.o_sub + 9] = 4;                                      EXPECT(render_ttf_check(T, sz) != NULL);

    /* the tables for kerning are taken out of the directory, and nothing else changes */
    enum { EXTRA = 3 };
    static const char tags[EXTRA][5] = { "GPOS", "kern", "GPOS" };
    static uint8_t K[2048], W[2048];
    const size_t dir = 12 + 16 * 7, add = 16 * EXTRA, ksz = sz + add + 12;
    memcpy(K, F.b, dir);
    memcpy(K + dir + add, F.b + dir, sz - dir);
    w16(K + 4, 7 + EXTRA);
    for (int i = 0; i < 7; i++) {
        uint8_t *r = K + 12 + 16 * i + 8;
        w32(r, (uint32_t)(((uint32_t)r[2] << 8 | r[3]) + add));
    }
    for (int i = 0; i < EXTRA; i++) {
        add_dir(K, 7 + i, tags[i], sz + add, 12);   /* 12 bytes behind the font */
        w32(K + 12 + 16 * (7 + i) + 4, 0x01020304u);  /* checksum: must stay */
    }
    w16(K + sz + add + 8, 10);                               /* an empty lookup list */
    memcpy(W, K, sizeof(W));
    for (int i = 0; i < EXTRA; i++) {
        memset(W + 12 + 16 * (7 + i), 0, 4);
    }
    memcpy(T, K, sizeof(T));
    EXPECT(render_ttf_check(T, ksz) == NULL);
    EXPECT(memcmp(T, W, sizeof(T)) == 0);
    EXPECT(render_ttf_check(T, ksz) == NULL);                /* again, as for a file that has none */
    memcpy(T, K, sizeof(T)); w16(T + sz + add + 8, 11);      EXPECT(render_ttf_check(T, ksz) != NULL); /* a broken one is still refused */
    memcpy(T, K, sizeof(T)); w32(T + 12 + 16 * 1 + 8, (uint32_t)(dir - 50));
    EXPECT(render_ttf_check(T, ksz) == NULL);                /* the checks look at the bytes as they are after the change */
    fresh(); EXPECT(render_ttf_check(T, sz) == NULL);        EXPECT(memcmp(T, F.b, sizeof(T)) == 0);  /* without them: unchanged */

    if (fails) { printf("%d failure(s)\n", fails); return 1; }
    printf("ttf check tests passed\n");
    return 0;
}
