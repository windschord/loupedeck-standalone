/* Helper of test_label_fit.js: rt_fit() of the firmware on the fonts of the page.
 * stdin: 7 line heights; then for each of the 7 sizes 97 widths (' '..'~', U+00B0, U+2022); then jobs "size w h bytes\n<text>".
 * stdout: "size lines bytes\n<text>\n" for each job. */
#include <stdio.h>
#include <stdlib.h>
#include "render_text.h"

static int lh[RT_SIZES], wd[RT_SIZES][97];

static int width(void *ctx, int size, const char *s)
{
    (void)ctx;
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p >= 32 && *p < 127) {
            n += wd[size][*p - 32];
        } else if (p[0] == 0xC2 && p[1] == 0xB0) {
            n += wd[size][95];
        } else if (p[0] == 0xE2 && p[1] == 0x80 && p[2] == 0xA2) {
            n += wd[size][96];
        } else if (*p >= 0xE3) {   /* the page: a character from U+2E80 is as wide as it is high (the test uses none between U+2E80 and U+2FFF) */
            n += rt_px[size];
        } else if (*p >= 0xC2) {
            n += (rt_px[size] * 6 + 5) / 10;
        }
    }
    return n;
}

static int line_h(void *ctx, int size)
{
    (void)ctx;
    return lh[size];
}

int main(void)
{
    for (int i = 0; i < RT_SIZES; i++) {
        if (scanf("%d", &lh[i]) != 1) {
            return 2;
        }
    }
    for (int i = 0; i < RT_SIZES * 97; i++) {
        if (scanf("%d", &wd[i / 97][i % 97]) != 1) {
            return 2;
        }
    }
    const rt_fonts_t f = { width, line_h, NULL };
    int start, w, h, n;
    while (scanf("%d %d %d %d", &start, &w, &h, &n) == 4) {
        char text[128], out[256];
        if (n >= (int)sizeof(text) || getchar() != '\n' || fread(text, 1, (size_t)n, stdin) != (size_t)n) {
            return 2;
        }
        text[n] = 0;
        int lines;
        const int size = rt_fit(text, start, RT_SIZES, w, h, &f, out, sizeof(out), &lines);
        int len = 0;
        while (out[len]) {
            len++;
        }
        printf("%d %d %d\n%s\n", size, lines, len, out);
    }
    return 0;
}
