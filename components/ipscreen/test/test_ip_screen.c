/* Host tests for ip_screen.c (REQ-0036): what opens and closes the screen, which inputs reach their normal work, what the keys show. */
#include <stdio.h>
#include <string.h>
#include "ip_screen.h"

static int s_checks, s_failed;
#define CHECK(c) do { s_checks++; if (!(c)) { s_failed++; printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define BTN   IP_SCREEN_BUTTON_ID
#define OTHER 0x08
#define DIAL  0x01

static ip_screen_t opened(uint64_t t)
{
    ip_screen_t m;
    ip_screen_reset(&m);
    ip_screen_button(&m, BTN, true, t - IP_SCREEN_HOLD_MS);
    ip_screen_tick(&m, t);
    ip_screen_button(&m, BTN, false, t + 10);
    return m;
}

static void test_short_press(void)
{
    ip_screen_t m;
    ip_screen_reset(&m);
    /* the press and the release both run, when they happen */
    CHECK(ip_screen_button(&m, BTN, true, 1000) == IP_INPUT_PASS);
    ip_screen_tick(&m, 1000 + IP_SCREEN_HOLD_MS - 1);
    CHECK(!m.open);
    CHECK(ip_screen_button(&m, BTN, false, 1000 + IP_SCREEN_HOLD_MS - 1) == IP_INPUT_PASS);
    CHECK(!m.open);
    /* the timer of that press runs late: no effect, also not on the next press */
    ip_screen_tick(&m, 1000 + IP_SCREEN_HOLD_MS);
    CHECK(!m.open);
    CHECK(ip_screen_button(&m, BTN, true, 20000) == IP_INPUT_PASS);
    ip_screen_tick(&m, 20000 + 100);
    CHECK(!m.open);
    CHECK(ip_screen_button(&m, BTN, false, 20200) == IP_INPUT_PASS);
    /* the other buttons and the dials work as usual, also while the button is held */
    CHECK(ip_screen_button(&m, BTN, true, 21000) == IP_INPUT_PASS);
    CHECK(ip_screen_button(&m, OTHER, true, 21100) == IP_INPUT_PASS);
    CHECK(ip_screen_button(&m, OTHER, false, 21200) == IP_INPUT_PASS);
    CHECK(ip_screen_button(&m, DIAL, true, 21300) == IP_INPUT_PASS);
    CHECK(ip_screen_rotate(&m) == IP_INPUT_PASS);
    CHECK(ip_screen_touch(&m, 0, IP_TOUCH_START, false) == IP_INPUT_PASS);
    CHECK(ip_screen_button(&m, BTN, false, 21400) == IP_INPUT_PASS);
    /* a timer that read the clock just before the press */
    ip_screen_button(&m, BTN, true, 25000);
    ip_screen_tick(&m, 24999);
    CHECK(!m.open);
    ip_screen_button(&m, BTN, false, 25100);
    /* holding another button never opens it */
    ip_screen_button(&m, OTHER, true, 30000);
    ip_screen_tick(&m, 30000 + IP_SCREEN_HOLD_MS);
    CHECK(!m.open);
}

static void test_hold(void)
{
    ip_screen_t m;
    ip_screen_reset(&m);
    ip_screen_button(&m, BTN, true, 1000);
    ip_screen_button(&m, OTHER, true, 1100);
    ip_screen_tick(&m, 1000 + IP_SCREEN_HOLD_MS);
    CHECK(m.open);      /* while the button is still held */
    /* the presses already ran, so their releases do too (a script can measure the time); the screen stays */
    CHECK(ip_screen_button(&m, BTN, false, 12000) == IP_INPUT_PASS);
    CHECK(ip_screen_button(&m, OTHER, false, 12100) == IP_INPUT_PASS);
    CHECK(m.open);
    /* released after the hold, before the timer ran */
    ip_screen_reset(&m);
    ip_screen_button(&m, BTN, true, 1000);
    CHECK(ip_screen_button(&m, BTN, false, 1000 + IP_SCREEN_HOLD_MS) == IP_INPUT_PASS);
    CHECK(m.open);
    ip_screen_tick(&m, IP_SCREEN_HOLD_MS);      /* read before it opened */
    CHECK(m.open);
    /* time is up */
    ip_screen_tick(&m, 1000 + IP_SCREEN_HOLD_MS + IP_SCREEN_SHOW_MS - 1);
    CHECK(m.open);
    ip_screen_tick(&m, 1000 + IP_SCREEN_HOLD_MS + IP_SCREEN_SHOW_MS);
    CHECK(!m.open);
}

static void test_close(void)
{
    static const uint8_t ids[] = { BTN, OTHER, DIAL, 0x0e };
    for (size_t i = 0; i < sizeof(ids); i++) {
        ip_screen_t m = opened(15000);
        CHECK(m.open);
        CHECK(ip_screen_rotate(&m) == IP_INPUT_SWALLOW);
        CHECK(m.open);
        CHECK(ip_screen_button(&m, ids[i], true, 16000) == IP_INPUT_SWALLOW);
        CHECK(!m.open);
        ip_screen_tick(&m, 16000 + IP_SCREEN_HOLD_MS);      /* closing with the same button held does not open it again */
        CHECK(!m.open);
        CHECK(ip_screen_button(&m, ids[i], false, 26500) == IP_INPUT_SWALLOW);
        /* back to normal */
        CHECK(ip_screen_button(&m, ids[i], true, 27000) == IP_INPUT_PASS);
        CHECK(ip_screen_button(&m, ids[i], false, 27100) == IP_INPUT_PASS);
    }
    ip_screen_t m = opened(15000);
    CHECK(ip_screen_touch(&m, 200, IP_TOUCH_START, false) == IP_INPUT_SWALLOW);
    CHECK(!m.open);
    CHECK(ip_screen_touch(&m, 200, IP_TOUCH_MOVE, false) == IP_INPUT_SWALLOW);
    CHECK(ip_screen_touch(&m, 3, IP_TOUCH_START, false) == IP_INPUT_PASS);     /* a second finger, after it closed */
    CHECK(ip_screen_touch(&m, 3, IP_TOUCH_END, false) == IP_INPUT_PASS);
    CHECK(ip_screen_touch(&m, 200, IP_TOUCH_END, false) == IP_INPUT_SWALLOW);
    CHECK(ip_screen_touch(&m, 200, IP_TOUCH_END, false) == IP_INPUT_PASS);
}

static void test_lost_events(void)
{
    ip_screen_t m = opened(15000);
    ip_screen_button(&m, OTHER, true, 16000);
    CHECK(ip_screen_button(&m, OTHER, true, 17000) == IP_INPUT_PASS);    /* the release got lost */
    CHECK(ip_screen_button(&m, OTHER, false, 17100) == IP_INPUT_PASS);
    CHECK(ip_screen_button(&m, BTN, false, 17200) == IP_INPUT_PASS);     /* a release without a press opens nothing */
    CHECK(!m.open);
    /* unplugged while held: nothing opens afterwards */
    ip_screen_button(&m, BTN, true, 18000);
    ip_screen_reset(&m);
    ip_screen_tick(&m, 18000 + IP_SCREEN_HOLD_MS);
    CHECK(!m.open);
    CHECK(ip_screen_button(&m, BTN, false, 29000) == IP_INPUT_PASS);
    CHECK(!m.open);
    /* the password reset took over */
    ip_screen_button(&m, BTN, true, 40000);
    ip_screen_taken(&m, false);
    ip_screen_tick(&m, 40000 + IP_SCREEN_HOLD_MS);
    CHECK(!m.open);
    m = opened(15000);
    ip_screen_taken(&m, false);
    CHECK(m.open);
    ip_screen_taken(&m, true);
    CHECK(!m.open);
}

static void test_covered(void)
{
    ip_screen_t m;
    ip_screen_reset(&m);
    CHECK(ip_screen_touch(&m, 1, IP_TOUCH_START, true) == IP_INPUT_SWALLOW);
    CHECK(ip_screen_touch(&m, 1, IP_TOUCH_END, false) == IP_INPUT_SWALLOW);     /* the password was set meanwhile */
    CHECK(ip_screen_touch(&m, 1, IP_TOUCH_START, false) == IP_INPUT_PASS);
    CHECK(ip_screen_touch(&m, 1, IP_TOUCH_END, true) == IP_INPUT_PASS);
}

static ip_view_t view(void)
{
    ip_view_t v = { .open = true, .net = IP_NET_READY, .ip = { 192, 168, 1, 23 }, .host = "loupedeck-standalone.local" };
    return v;
}

static bool shows(const ip_view_t *v, int idx, int cols, const char *text)
{
    ip_cell_t c;
    return ip_view_cell(v, idx, cols, 3, &c) && !strcmp(c.text, text);
}

static bool blank(const ip_view_t *v, int idx, int cols)
{
    ip_cell_t c;
    return ip_view_cell(v, idx, cols, 3, &c) && !c.text[0] && !c.bits;
}

/* The frame of the device covers 5 px on every side of a key: no part of a bitmap may be there. */
static bool inside_frame(const ip_cell_t *c)
{
    static uint16_t px[IP_CELL_SIZE * IP_CELL_SIZE];
    ip_cell_draw(c, px);
    for (int i = 0; i < IP_CELL_SIZE * IP_CELL_SIZE; i++) {
        const int x = i % IP_CELL_SIZE, y = i / IP_CELL_SIZE;
        if (px[i] != c->bg565 && (x < 5 || x >= IP_CELL_SIZE - 5 || y < 5 || y >= IP_CELL_SIZE - 5)) {
            return false;
        }
    }
    return true;
}

static void test_ready(void)
{
    ip_view_t v = view();
    for (int cols = 4; cols <= 5; cols++) {
        CHECK(shows(&v, 0, cols, "192.") && shows(&v, 1, cols, "168.") && shows(&v, 2, cols, "1.") && shows(&v, 3, cols, "23"));
        for (int i = cols; i < 2 * cols; i++) {
            CHECK(blank(&v, i, cols));
        }
        ip_cell_t c;
        CHECK(ip_view_cell(&v, 2 * cols, cols, 3, &c) && c.bits && inside_frame(&c));
        CHECK(shows(&v, 2 * cols + 1, cols, "loupedeck") && shows(&v, 2 * cols + 2, cols, "-standalone") && shows(&v, 2 * cols + 3, cols, ".local"));
    }
    CHECK(blank(&v, 4, 5) && blank(&v, 14, 5));
    ip_cell_t c;
    v.open = false;
    CHECK(!ip_view_cell(&v, 0, 4, 3, &c));
    v.open = true;
    CHECK(!ip_view_cell(&v, -1, 4, 3, &c) && !ip_view_cell(&v, 0, 3, 3, &c) && !ip_view_cell(&v, 0, 4, 2, &c));
}

static void test_setup(void)
{
    ip_view_t v = view();
    v.setup = true;
    v.open = false;
    ip_cell_t c;
    for (int cols = 4; cols <= 5; cols++) {     /* the setup code stays on keys 4..7 */
        CHECK(shows(&v, 0, cols, "192.") && shows(&v, 3, cols, "23") && shows(&v, 9, cols, "loupedeck"));
        for (int i = 4; i < 8; i++) {
            CHECK(!ip_view_cell(&v, i, cols, 3, &c));
        }
        CHECK(!ip_view_cell(&v, 12, cols, 3, &c));
    }
    v.open = true;
    CHECK(blank(&v, 5, 4) && blank(&v, 13, 5));
}

/* Without an address its place says why, and no key shows an old one. */
static void test_no_address(void)
{
    static const ip_net_t nets[] = { IP_NET_ACQUIRING, IP_NET_NO_CABLE, IP_NET_FAILED };
    const uint8_t *seen[3] = { NULL };
    for (int n = 0; n < 3; n++) {
        ip_view_t v = view();
        v.net = nets[n];
        ip_cell_t c;
        for (int i = 0; i < 4; i++) {
            CHECK(ip_view_cell(&v, i, 4, 3, &c) && c.bits && !c.text[0] && inside_frame(&c));
            seen[n] = i == 0 ? c.bits : seen[n];
        }
        for (int i = 4; i < 12; i++) {
            CHECK(blank(&v, i, 4));
        }
    }
    CHECK(seen[0] != seen[1] && seen[1] != seen[2] && seen[0] != seen[2]);
}

static void test_host_names(void)
{
    static const char *const hosts[] = { "a.local", "loupedeck-standalone-2.local", "loupedeck-standalone-livingroom.local", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.local",
                                         "a-bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb.local", "" };
    for (size_t h = 0; h < sizeof(hosts) / sizeof(hosts[0]); h++) {
        ip_view_t v = view();
        snprintf(v.host, sizeof(v.host), "%s", hosts[h]);
        char all[128] = "";
        for (int i = 9; i < 12; i++) {
            ip_cell_t c;
            CHECK(ip_view_cell(&v, i, 4, 3, &c));
            for (const char *line = strtok(c.text, "\n"); line; line = strtok(NULL, "\n")) {
                CHECK(strlen(line) <= 11);      /* a key breaks a notice only at spaces and cuts a longer line (REQ-0056) */
                strcat(all, line);
            }
        }
        CHECK(!strcmp(all, hosts[h]));
    }
}

static void test_draw(void)
{
    static uint16_t px[IP_CELL_SIZE * IP_CELL_SIZE + 1];
    ip_view_t v = view();
    ip_cell_t c;
    v.net = IP_NET_NO_CABLE;
    CHECK(ip_view_cell(&v, 1, 4, 3, &c));
    px[IP_CELL_SIZE * IP_CELL_SIZE] = 0x1234;
    ip_cell_draw(&c, px);
    int fg = 0, bg = 0;
    for (int i = 0; i < IP_CELL_SIZE * IP_CELL_SIZE; i++) {
        fg += px[i] == c.fg565;
        bg += px[i] == c.bg565;
    }
    CHECK(fg > 100 && fg + bg == IP_CELL_SIZE * IP_CELL_SIZE && px[0] == c.bg565);
    CHECK(px[IP_CELL_SIZE * IP_CELL_SIZE] == 0x1234);
    const uint32_t sig = c.sig;
    CHECK(ip_view_cell(&v, 1, 4, 3, &c) && c.sig == sig);
    CHECK(ip_view_cell(&v, 2, 4, 3, &c) && c.sig != sig);
    CHECK(ip_view_cell(&v, 5, 4, 3, &c) && !c.bits);
    ip_cell_draw(&c, px);
    CHECK(px[4000] == 0);
    v = view();
    CHECK(ip_view_cell(&v, 3, 4, 3, &c));
    const uint32_t before = c.sig;
    v.ip[3] = 24;
    CHECK(ip_view_cell(&v, 3, 4, 3, &c) && c.sig != before);
}

int main(void)
{
    test_short_press();
    test_hold();
    test_close();
    test_lost_events();
    test_covered();
    test_ready();
    test_setup();
    test_no_address();
    test_host_names();
    test_draw();
    printf("ip_screen: %d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
