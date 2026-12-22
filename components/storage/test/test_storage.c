#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sd_message.h"

static int s_fail, s_checks;
#define CHECK(cond) do { s_checks++; if (!(cond)) { s_fail++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#define N (SD_MESSAGE_KEY_SIZE * SD_MESSAGE_KEY_SIZE)

static int lit(storage_state_t st, int index, int cols, int rows)
{
    static uint16_t px[N + 2];
    memset(px, 0x5a, sizeof(px));
    sd_message_render_key(st, index, cols, rows, px + 1);
    CHECK(px[0] == 0x5a5a && px[N + 1] == 0x5a5a);   /* stays inside the 90x90 buffer */
    int n = 0;
    for (int i = 1; i <= N; i++) {
        CHECK(px[i] == 0 || px[i] == 0xffff);
        n += px[i] != 0;
    }
    return n;
}

/* REQ-0023: which keys carry text, on the Live (4x3) and the Live S (5x3) */
static void test_sd_message(void)
{
    for (int i = 0; i < 12; i++) {
        CHECK((lit(STORAGE_NO_CARD, i, 4, 3) > 0) == (i / 4 == 1));
        CHECK((lit(STORAGE_UNREADABLE, i, 4, 3) > 0) == (i / 4 >= 1));
        CHECK(lit(STORAGE_READY, i, 4, 3) == 0);
    }
    for (int i = 0; i < 15; i++) {
        CHECK((lit(STORAGE_NO_CARD, i, 5, 3) > 0) == (i / 5 == 1 && i % 5 < 4));
    }
    CHECK(lit(STORAGE_NO_CARD, -1, 4, 3) == 0);
    CHECK(lit(STORAGE_NO_CARD, 12, 4, 3) == 0);
    CHECK(lit(STORAGE_NO_CARD, 0, 3, 3) == 0);       /* a grid that cannot hold the text */
    CHECK(lit(STORAGE_UNREADABLE, 0, 4, 1) == 0);
}

int main(void)
{
    test_sd_message();
    printf("storage tests: %d checks, %d failed\n", s_checks, s_fail);
    return s_fail ? EXIT_FAILURE : EXIT_SUCCESS;
}
