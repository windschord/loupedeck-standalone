#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "render_ttf.h"

static int fails;
#define EXPECT(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); fails++; } } while (0)

static void p32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

/* sfnt with the given tables, each (tag, len) placed back to back after the directory */
static size_t build(uint8_t *b, size_t cap, uint32_t ver, const char *const *tags, const uint32_t *lens, int n)
{
    memset(b, 0, cap);
    p32(b, ver);
    b[4] = 0; b[5] = (uint8_t)n;
    size_t off = 12 + 16 * (size_t)n;
    for (int i = 0; i < n; i++) {
        memcpy(b + 12 + 16 * i, tags[i], 4);
        p32(b + 12 + 16 * i + 8, (uint32_t)off);
        p32(b + 12 + 16 * i + 12, lens[i]);
        off += lens[i];
    }
    return off;
}

int main(void)
{
    static uint8_t b[4096];
    const char *ttf[] = { "cmap", "head", "hhea", "hmtx", "loca", "glyf" };
    const uint32_t ttfl[] = { 8, 54, 36, 8, 8, 8 };
    size_t sz = build(b, sizeof(b), 0x00010000u, ttf, ttfl, 6);
    EXPECT(render_ttf_check(b, sz) == NULL);                 /* valid TrueType layout */
    EXPECT(render_ttf_check(b, sz - 1) != NULL);             /* truncated: last table past EOF */

    const char *cff[] = { "cmap", "head", "hhea", "hmtx", "CFF " };
    const uint32_t cffl[] = { 8, 54, 36, 8, 8 };
    sz = build(b, sizeof(b), 0x4F54544Fu, cff, cffl, 5);
    EXPECT(render_ttf_check(b, sz) == NULL);                 /* valid OpenType-CFF layout */

    sz = build(b, sizeof(b), 0x00010000u, ttf, ttfl, 6);
    EXPECT(render_ttf_check(NULL, 100) != NULL);
    EXPECT(render_ttf_check(b, 11) != NULL);                 /* shorter than header */
    EXPECT(render_ttf_check(b, 0) != NULL);

    uint8_t t[4096];
    memcpy(t, b, sizeof(t));
    t[4] = 0xff; t[5] = 0xff;                                /* huge numTables (65535) */
    EXPECT(render_ttf_check(t, sz) != NULL);
    t[4] = 0; t[5] = 0;                                      /* zero tables */
    EXPECT(render_ttf_check(t, sz) != NULL);
    t[4] = 0; t[5] = 6;
    EXPECT(render_ttf_check(t, 12 + 16 * 6 - 1) != NULL);    /* directory itself truncated */

    memcpy(t, b, sizeof(t));
    p32(t + 12 + 8, (uint32_t)sz + 1);                       /* offset past EOF */
    EXPECT(render_ttf_check(t, sz) != NULL);
    memcpy(t, b, sizeof(t));
    p32(t + 12 + 8, 0xfffffff8u); p32(t + 12 + 12, 0x10u);   /* offset+len wraps 32 bit */
    EXPECT(render_ttf_check(t, sz) != NULL);
    memcpy(t, b, sizeof(t));
    p32(t + 12 + 12, 0xffffffffu);                           /* length alone exceeds file */
    EXPECT(render_ttf_check(t, sz) != NULL);

    memcpy(t, b, sizeof(t));
    memcpy(t + 12, "xmap", 4);                               /* cmap missing */
    EXPECT(render_ttf_check(t, sz) != NULL);
    memcpy(t, b, sizeof(t));
    p32(t + 12 + 16 + 12, 20);                               /* head too short for fields stb reads */
    EXPECT(render_ttf_check(t, sz) != NULL);
    memcpy(t, b, sizeof(t));
    memcpy(t + 12 + 16 * 5, "xxxx", 4);                      /* glyf missing, no CFF */
    EXPECT(render_ttf_check(t, sz) != NULL);
    memcpy(t, b, sizeof(t));
    t[0] = 'X';                                              /* bad version */
    EXPECT(render_ttf_check(t, sz) != NULL);

    /* header-only magic with a big file, as accepted by the upload handler: must be rejected */
    memset(t, 0, sizeof(t));
    t[1] = 1;
    EXPECT(render_ttf_check(t, sizeof(t)) != NULL);
    t[5] = 255;
    EXPECT(render_ttf_check(t, sizeof(t)) != NULL);

    if (fails) { printf("%d failure(s)\n", fails); return 1; }
    printf("ttf check tests passed\n");
    return 0;
}
