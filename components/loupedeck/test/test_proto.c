/*
 * Host-side tests of ld_proto.c (table driven). Build/run: components/loupedeck/test/run_host_test.sh
 * Uses plain CHECK (not assert) so the tests still work with -DNDEBUG.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ld_proto.h"

static int g_checks, g_fail;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_fail++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

/* ---- frame recorder ---- */
#define MAX_FRAMES 16
typedef struct {
    int n;
    size_t len[MAX_FRAMES];
    uint8_t data[MAX_FRAMES][LD_RX_MAX_PAYLOAD];
} rec_t;

static void rec_cb(const uint8_t *p, size_t l, void *a)
{
    rec_t *r = a;
    if (r->n < MAX_FRAMES && l <= LD_RX_MAX_PAYLOAD) {
        r->len[r->n] = l;
        memcpy(r->data[r->n], p, l);
    }
    r->n++;
}

/* Feed `in` in chunks of `chunk` bytes (0 = all at once). */
static void feed_chunked(ld_rx_t *rx, rec_t *r, const uint8_t *in, size_t n, size_t chunk)
{
    if (chunk == 0) {
        chunk = n ? n : 1;
    }
    for (size_t off = 0; off < n; off += chunk) {
        size_t c = (n - off) < chunk ? (n - off) : chunk;
        ld_rx_feed(rx, in + off, c, rec_cb, r);
    }
}

/* ---- ld_ws_prefix ---- */
static void test_ws_prefix(void)
{
    static const struct { size_t payload; size_t plen; uint8_t b1; uint32_t len32; } T[] = {
        { 0,    6,  0x80, 0 },        /* empty payload */
        { 1,    6,  0x81, 0 },
        { 125,  6,  0xfd, 0 },        /* largest short form */
        { 126,  14, 0xff, 126 },      /* first long form */
        { 127,  14, 0xff, 127 },      /* 0x80+127 would collide with the 0xff marker */
        { 128,  14, 0xff, 128 },      /* 0x80+128 would overflow a byte */
        { 255,  14, 0xff, 255 },
        { 256,  14, 0xff, 256 },
        { 4000, 14, 0xff, 4000 },
        { 0x10000, 14, 0xff, 0x10000 },
        { 0x01020304, 14, 0xff, 0x01020304 },
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        uint8_t h[LD_WS_HDR_MAX];
        memset(h, 0xAA, sizeof h); /* the function must overwrite the whole buffer */
        size_t n = ld_ws_prefix(h, T[i].payload);
        CHECK(n == T[i].plen);
        CHECK(h[0] == LD_WS_MAGIC);
        CHECK(h[1] == T[i].b1);
        for (int k = 2; k < 6; k++) {
            CHECK(h[k] == 0);
        }
        if (T[i].plen == 14) {
            uint32_t v = ((uint32_t)h[6] << 24) | ((uint32_t)h[7] << 16) | ((uint32_t)h[8] << 8) | h[9];
            CHECK(v == T[i].len32);
            for (int k = 10; k < 14; k++) {
                CHECK(h[k] == 0);
            }
        } else {
            for (int k = 6; k < LD_WS_HDR_MAX; k++) {
                CHECK(h[k] == 0);
            }
        }
    }
}

/* ---- ld_pkt_header ---- */
static void test_pkt_header(void)
{
    static const struct { size_t data_len; uint8_t len; } T[] = {
        { 0, 3 }, { 1, 4 }, { 251, 254 }, { 252, 255 }, { 253, 255 }, { 1000, 255 },
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        uint8_t ph[LD_PKT_HDR_LEN];
        ld_pkt_header(ph, 0x09, 0x7f, T[i].data_len);
        CHECK(ph[0] == T[i].len);
        CHECK(ph[1] == 0x09);
        CHECK(ph[2] == 0x7f);
    }
}

/* REQ-0002 */
/* ---- ld_pkt_parse ---- */
static void test_pkt_parse(void)
{
    ld_pkt_t p;
    /* too short for a header */
    static const uint8_t s0[] = { 0 };
    CHECK(!ld_pkt_parse(s0, 0, &p));
    CHECK(!ld_pkt_parse(s0, 1, &p));
    static const uint8_t s2[] = { 0x03, 0x01 };
    CHECK(!ld_pkt_parse(s2, 2, &p));
    /* exactly a header */
    static const uint8_t h3[] = { 0x03, 0x07, 0x09 };
    CHECK(ld_pkt_parse(h3, 3, &p) && p.cmd == 7 && p.tid == 9 && p.data_len == 0);
    /* inner length byte < 3 (0,1,2): must not underflow; data_len = 0 */
    for (uint8_t l = 0; l < 3; l++) {
        const uint8_t b[] = { l, 0x01, 0x02, 0xaa, 0xbb };
        CHECK(ld_pkt_parse(b, sizeof b, &p) && p.cmd == 1 && p.tid == 2 && p.data_len == 0);
    }
    /* inner length shorter than the buffer: data is cut to the inner length */
    const uint8_t sh[] = { 0x05, 0x01, 0x02, 0xaa, 0xbb, 0xcc, 0xdd };
    CHECK(ld_pkt_parse(sh, sizeof sh, &p) && p.data_len == 2 && p.data[0] == 0xaa && p.data[1] == 0xbb);
    /* inner length longer than the buffer: data is cut to what we have (no over-read) */
    const uint8_t lo[] = { 0xff, 0x01, 0x02, 0xaa };
    CHECK(ld_pkt_parse(lo, sizeof lo, &p) && p.data_len == 1 && p.data[0] == 0xaa);
    /* inner length equals the buffer */
    const uint8_t eq[] = { 0x05, 0x01, 0x02, 0x11, 0x22 };
    CHECK(ld_pkt_parse(eq, sizeof eq, &p) && p.data_len == 2);
}

/* ---- decoders ---- */
static void test_decoders(void)
{
    ld_pkt_t p = { .cmd = 0, .tid = 0 };
    uint8_t id = 0xee; bool pr = false; int8_t d = 0;
    uint16_t x = 0, y = 0; uint8_t tid = 0;

    /* tick: cmd=0x00 len=4 {0x04,0x00,0x00,<ts>} -> data_len 1 -> ignored by the button decoder */
    static const uint8_t tick[] = { 0x04, 0x00, 0x00, 0x5a };
    CHECK(ld_pkt_parse(tick, sizeof tick, &p) && p.data_len == 1);
    CHECK(!ld_decode_button(&p, &id, &pr));
    CHECK(id == 0xee); /* outputs untouched on failure */
    CHECK(!ld_decode_knob(&p, &id, &d));
    CHECK(!ld_decode_touch(&p, &x, &y, &tid));

    /* button press (0x00) / release (!=0) */
    static const uint8_t bp[] = { 0x05, 0x00, 0x01, 0x07, 0x00 };
    static const uint8_t br[] = { 0x05, 0x00, 0x01, 0x07, 0x01 };
    CHECK(ld_pkt_parse(bp, sizeof bp, &p) && ld_decode_button(&p, &id, &pr) && id == 7 && pr);
    CHECK(ld_pkt_parse(br, sizeof br, &p) && ld_decode_button(&p, &id, &pr) && id == 7 && !pr);

    /* knob: signed delta */
    static const struct { uint8_t raw; int8_t delta; } K[] = {
        { 0x01, 1 }, { 0xff, -1 }, { 0x7f, 127 }, { 0x80, -128 }, { 0x00, 0 },
    };
    for (size_t i = 0; i < sizeof K / sizeof K[0]; i++) {
        const uint8_t kn[] = { 0x05, 0x01, 0x01, 0x03, K[i].raw };
        CHECK(ld_pkt_parse(kn, sizeof kn, &p) && ld_decode_knob(&p, &id, &d) && id == 3 && d == K[i].delta);
    }
    /* knob / button with 1 data byte */
    static const uint8_t k1[] = { 0x04, 0x01, 0x01, 0x03 };
    CHECK(ld_pkt_parse(k1, sizeof k1, &p) && !ld_decode_knob(&p, &id, &d) && !ld_decode_button(&p, &id, &pr));
}

/* touch start/move/end: same wire layout for 0x4d/0x52 (start/move) and 0x6d/0x72 (end) */
static void test_touch(void)
{
    static const struct {
        uint8_t cmd; uint8_t xh, xl, yh, yl, id; uint16_t x, y;
    } T[] = {
        { LD_CMD_TOUCH,        0x00, 0x73, 0x00, 0xe2, 0x13, 115, 226 },   /* start/move */
        { LD_CMD_TOUCH_CT,     0x01, 0x90, 0x00, 0x10, 0x14, 400, 16 },
        { LD_CMD_TOUCH_END,    0x00, 0x73, 0x00, 0xe2, 0x13, 115, 226 },   /* end */
        { LD_CMD_TOUCH_END_CT, 0x01, 0x90, 0x00, 0x10, 0x14, 400, 16 },
        { LD_CMD_TOUCH,        0x00, 0x00, 0x00, 0x00, 0x00, 0, 0 },       /* origin */
        { LD_CMD_TOUCH,        0xff, 0xff, 0xff, 0xff, 0xff, 65535, 65535 },/* extremes, no sign extension */
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        const uint8_t b[] = { 0x09, T[i].cmd, 0x09, 0x00, T[i].xh, T[i].xl, T[i].yh, T[i].yl, T[i].id };
        ld_pkt_t p; uint16_t x, y; uint8_t id;
        CHECK(ld_pkt_parse(b, sizeof b, &p) && p.cmd == T[i].cmd);
        CHECK(ld_decode_touch(&p, &x, &y, &id) && x == T[i].x && y == T[i].y && id == T[i].id);
    }
    /* truncated touch (5 data bytes) is rejected */
    const uint8_t tr[] = { 0x08, LD_CMD_TOUCH, 0x09, 0x00, 0x00, 0x73, 0x00, 0xe2 };
    ld_pkt_t p; uint16_t x, y; uint8_t id;
    CHECK(ld_pkt_parse(tr, sizeof tr, &p) && p.data_len == 5 && !ld_decode_touch(&p, &x, &y, &id));
}

/* REQ-0002 */
/* ---- RX reassembly ---- */
static void test_rx_basic(void)
{
    ld_rx_t rx; rec_t r;

    /* NULL callback must not crash and still consume the frame */
    ld_rx_reset(&rx);
    static const uint8_t f1[] = { 0x82, 0x03, 0x01, 0x02, 0x03 };
    ld_rx_feed(&rx, f1, sizeof f1, NULL, NULL);
    CHECK(rx.len == 0);

    /* zero-length frame: consumed, no callback; the next frame is still delivered */
    memset(&r, 0, sizeof r); ld_rx_reset(&rx);
    static const uint8_t z[] = { 0x82, 0x00, 0x82, 0x03, 0x01, 0x02, 0x03 };
    feed_chunked(&rx, &r, z, sizeof z, 0);
    CHECK(r.n == 1 && r.len[0] == 3 && rx.len == 0);

    /* inner payload shorter than a packet header (len 1,2) is delivered raw; parse rejects it */
    memset(&r, 0, sizeof r); ld_rx_reset(&rx);
    static const uint8_t sm[] = { 0x82, 0x01, 0x05, 0x82, 0x02, 0x05, 0x06 };
    feed_chunked(&rx, &r, sm, sizeof sm, 0);
    CHECK(r.n == 2 && r.len[0] == 1 && r.len[1] == 2);
    ld_pkt_t p;
    CHECK(!ld_pkt_parse(r.data[0], r.len[0], &p) && !ld_pkt_parse(r.data[1], r.len[1], &p));

    /* leading junk (including bytes that look like lengths) is dropped up to the first 0x82 */
    memset(&r, 0, sizeof r); ld_rx_reset(&rx);
    static const uint8_t j[] = { 0x00, 0xff, 0x11, 0x82, 0x03, 0xa, 0xb, 0xc };
    feed_chunked(&rx, &r, j, sizeof j, 0);
    CHECK(r.n == 1 && r.len[0] == 3 && r.data[0][0] == 0xa && r.data[0][2] == 0xc);

    /* junk-only input leaves the buffer empty (no growth) */
    memset(&r, 0, sizeof r); ld_rx_reset(&rx);
    uint8_t junk[1000]; for (size_t i = 0; i < sizeof junk; i++) junk[i] = (uint8_t)(i % 0x82);
    feed_chunked(&rx, &r, junk, sizeof junk, 7);
    CHECK(r.n == 0 && rx.len == 0);

    /* an 0x82 inside a payload does not start a new frame */
    memset(&r, 0, sizeof r); ld_rx_reset(&rx);
    static const uint8_t in[] = { 0x82, 0x04, 0x82, 0x82, 0x05, 0x06, 0x82, 0x01, 0x09 };
    feed_chunked(&rx, &r, in, sizeof in, 0);
    CHECK(r.n == 2 && r.len[0] == 4 && r.data[0][0] == 0x82 && r.data[0][1] == 0x82 && r.len[1] == 1 && r.data[1][0] == 9);

    /* a stray 0x82 between frames is taken as a frame header; its "length" (the next 0x82 = 130) swallows
     * following bytes. There is no resync marker in this protocol; assert the documented behaviour:
     * nothing is delivered until 130 bytes arrive, nothing crashes and the buffer stays bounded. */
    memset(&r, 0, sizeof r); ld_rx_reset(&rx);
    static const uint8_t st[] = { 0x82, 0x82, 0x03, 0x01, 0x02, 0x03 };
    feed_chunked(&rx, &r, st, sizeof st, 0);
    CHECK(r.n == 0 && rx.len == sizeof st);
    uint8_t pad[130 - 4] = { 0 };                 /* complete the 130 byte "frame" */
    feed_chunked(&rx, &r, pad, sizeof pad, 0);
    CHECK(r.n == 1 && r.len[0] == 130 && rx.len == 0);

    /* a lone stray 0x82 at the very end is kept (could be a frame start) and completes later */
    memset(&r, 0, sizeof r); ld_rx_reset(&rx);
    static const uint8_t t1[] = { 0x01, 0x82 };
    feed_chunked(&rx, &r, t1, sizeof t1, 0);
    CHECK(r.n == 0 && rx.len == 1);
    static const uint8_t t2[] = { 0x01, 0x42 };
    feed_chunked(&rx, &r, t2, sizeof t2, 0);
    CHECK(r.n == 1 && r.len[0] == 1 && r.data[0][0] == 0x42 && rx.len == 0);

    /* ld_rx_reset drops a partial frame */
    memset(&r, 0, sizeof r);
    static const uint8_t part[] = { 0x82, 0x05, 0x01 };
    ld_rx_feed(&rx, part, sizeof part, rec_cb, &r);
    CHECK(rx.len == 3);
    ld_rx_reset(&rx);
    CHECK(rx.len == 0);

    /* n == 0 is a no-op */
    ld_rx_feed(&rx, part, 0, rec_cb, &r);
    CHECK(r.n == 0 && rx.len == 0);
}

/* maximum length receive (255 byte payload) incl. 0xff content and 0x82 content, any chunking */
static void test_rx_max_and_split(void)
{
    uint8_t frame[2 + LD_RX_MAX_PAYLOAD];
    frame[0] = LD_WS_MAGIC; frame[1] = LD_RX_MAX_PAYLOAD;
    for (size_t i = 0; i < LD_RX_MAX_PAYLOAD; i++) {
        frame[2 + i] = (i % 5 == 0) ? 0x82 : (uint8_t)i;
    }
    ld_rx_t rx; rec_t r;

    memset(&r, 0, sizeof r); ld_rx_reset(&rx);
    feed_chunked(&rx, &r, frame, sizeof frame, 0);
    CHECK(r.n == 1 && r.len[0] == LD_RX_MAX_PAYLOAD && memcmp(r.data[0], frame + 2, LD_RX_MAX_PAYLOAD) == 0 && rx.len == 0);

    /* two max frames back to back in one chunk */
    uint8_t two[2 * sizeof frame];
    memcpy(two, frame, sizeof frame); memcpy(two + sizeof frame, frame, sizeof frame);
    memset(&r, 0, sizeof r); ld_rx_reset(&rx);
    feed_chunked(&rx, &r, two, sizeof two, 0);
    CHECK(r.n == 2 && rx.len == 0);

    /* every fixed chunk size 1..N: result must be identical to the one-shot feed */
    for (size_t chunk = 1; chunk <= sizeof two; chunk++) {
        memset(&r, 0, sizeof r); ld_rx_reset(&rx);
        feed_chunked(&rx, &r, two, sizeof two, chunk);
        CHECK(r.n == 2 && r.len[0] == LD_RX_MAX_PAYLOAD && r.len[1] == LD_RX_MAX_PAYLOAD
              && memcmp(r.data[1], frame + 2, LD_RX_MAX_PAYLOAD) == 0 && rx.len == 0);
    }

    /* mixed stream: junk, button, zero-length, knob, tick, touch; split at EVERY byte offset in two chunks */
    static const uint8_t stream[] = {
        0x11, 0x22,                                            /* junk */
        0x82, 0x05, 0x05, 0x00, 0x00, 0x09, 0x00,              /* button 9 pressed */
        0x82, 0x00,                                            /* zero length */
        0x82, 0x05, 0x05, 0x01, 0x00, 0x05, 0xff,              /* knob 5 -1 */
        0x33,                                                  /* junk */
        0x82, 0x04, 0x04, 0x00, 0x00, 0x5a,                    /* tick */
        0x82, 0x09, 0x09, 0x4d, 0x00, 0x00, 0x00, 0x73, 0x00, 0xe2, 0x13, /* touch (len byte 0x09 covers 9) */
    };
    for (size_t cut = 0; cut <= sizeof stream; cut++) {
        memset(&r, 0, sizeof r); ld_rx_reset(&rx);
        ld_rx_feed(&rx, stream, cut, rec_cb, &r);
        ld_rx_feed(&rx, stream + cut, sizeof stream - cut, rec_cb, &r);
        CHECK(r.n == 4 && rx.len == 0);
        if (r.n == 4) {
            ld_pkt_t p; uint8_t id; bool pr; int8_t d; uint16_t x, y; uint8_t t;
            CHECK(ld_pkt_parse(r.data[0], r.len[0], &p) && ld_decode_button(&p, &id, &pr) && id == 9 && pr);
            CHECK(ld_pkt_parse(r.data[1], r.len[1], &p) && ld_decode_knob(&p, &id, &d) && id == 5 && d == -1);
            CHECK(ld_pkt_parse(r.data[2], r.len[2], &p) && !ld_decode_button(&p, &id, &pr));
            CHECK(ld_pkt_parse(r.data[3], r.len[3], &p) && ld_decode_touch(&p, &x, &y, &t) && x == 115 && y == 226 && t == 0x13);
        }
    }
    /* and byte-at-a-time */
    memset(&r, 0, sizeof r); ld_rx_reset(&rx);
    feed_chunked(&rx, &r, stream, sizeof stream, 1);
    CHECK(r.n == 4 && rx.len == 0);
}

/* wire round trip: ws prefix + packet is what the device parser expects (length byte covers cmd+tid+data) */
static void test_roundtrip(void)
{
    uint8_t hdr[LD_PKT_HDR_LEN];
    ld_pkt_header(hdr, LD_CMD_SET_BRIGHTNESS, 1, 1);
    CHECK(hdr[0] == 4 && hdr[1] == 0x09 && hdr[2] == 1);
    uint8_t ws[LD_WS_HDR_MAX];
    CHECK(ld_ws_prefix(ws, 4) == 6 && ws[1] == 0x84);
}

static void test_side_slots(void)
{
    static const uint16_t exp[7][2] = { {0, 0}, {0, 0}, {0, 90}, {0, 180}, {420, 0}, {420, 90}, {420, 180} };
    for (uint8_t id = 1; id <= 6; id++) {
        uint16_t x = 999, y = 999;
        CHECK(ld_side_slot(id, &x, &y));
        CHECK(x == exp[id][0] && y == exp[id][1]);
        /* every slot is a 60x90 rect inside the 480x270 screen and clear of the key area x=60..419 */
        CHECK(x + LD_SIDE_W <= 60 || x >= 420);
        CHECK(x + LD_SIDE_W <= 480 && y + LD_SIDE_H <= 270);
    }
    uint16_t x = 7, y = 8;
    CHECK(!ld_side_slot(0, &x, &y) && !ld_side_slot(7, &x, &y) && !ld_side_slot(255, &x, &y));
    CHECK(x == 7 && y == 8);   /* untouched on failure */
    CHECK(LD_SIDE_PIXELS == 5400);
}

static void test_bar_fill(void)
{
    CHECK(ld_bar_fill(0, 0, 100, 52) == 0);
    CHECK(ld_bar_fill(100, 0, 100, 52) == 52);
    CHECK(ld_bar_fill(50, 0, 100, 52) == 26);
    CHECK(ld_bar_fill(1, 0, 100, 52) == 1);      /* 0.52 rounds up */
    CHECK(ld_bar_fill(-5, 0, 100, 52) == 0);     /* clamped */
    CHECK(ld_bar_fill(500, 0, 100, 52) == 52);
    CHECK(ld_bar_fill(0, -50, 50, 80) == 40);    /* negative range */
    CHECK(ld_bar_fill(0.25, 0, 1, 80) == 20);    /* real values */
    CHECK(ld_bar_fill(5, 10, 10, 52) == 0);      /* empty range */
    CHECK(ld_bar_fill(5, 10, 0, 52) == 0);       /* inverted range */
    CHECK(ld_bar_fill(0.0 / 0.0, 0, 100, 52) == 0);
    CHECK(ld_bar_fill(5, 0, 100, 0) == 0 && ld_bar_fill(5, 0, 100, -3) == 0);
    CHECK(ld_bar_fill(1e300, 0, 100, 52) == 52);
}

static void test_format_value(void)
{
    char b[16];
    CHECK(ld_format_value(b, sizeof b, 42) == 2 && !strcmp(b, "42"));
    CHECK(ld_format_value(b, sizeof b, -3) == 2 && !strcmp(b, "-3"));
    CHECK(ld_format_value(b, sizeof b, 0) == 1 && !strcmp(b, "0"));
    CHECK(ld_format_value(b, sizeof b, 0.5) == 3 && !strcmp(b, "0.5"));
    CHECK(!strcmp((ld_format_value(b, sizeof b, -12.34), b), "-12.3"));
    CHECK(!strcmp((ld_format_value(b, sizeof b, 0.0 / 0.0), b), "--"));
    CHECK(!strcmp((ld_format_value(b, sizeof b, 1.0 / 0.0), b), "--"));
    CHECK(!strcmp((ld_format_value(b, sizeof b, -1e9), b), "--"));
    CHECK(!strcmp((ld_format_value(b, sizeof b, 999999999), b), "999999999"));
    CHECK(ld_format_value(b, 3, 12345) == 2 && !strcmp(b, "12"));   /* truncated, still terminated */
    CHECK(ld_format_value(b, 1, 5) == 0 && b[0] == 0);
    CHECK(ld_format_value(NULL, 4, 5) == 0 && ld_format_value(b, 0, 5) == 0);

    /* rounding: classify the value rounded to one decimal */
    CHECK(!strcmp((ld_format_value(b, sizeof b, -0.04), b), "0"));        /* no negative zero */
    CHECK(!strcmp((ld_format_value(b, sizeof b, -0.0), b), "0"));
    CHECK(!strcmp((ld_format_value(b, sizeof b, 0.04), b), "0"));
    CHECK(!strcmp((ld_format_value(b, sizeof b, -0.05), b), "-0.1"));
    CHECK(!strcmp((ld_format_value(b, sizeof b, 0.96), b), "1"));         /* rounds to an integer */
    CHECK(!strcmp((ld_format_value(b, sizeof b, 999999999.96), b), "--")); /* rounds up to 1e9 */
    CHECK(!strcmp((ld_format_value(b, sizeof b, -999999999.96), b), "--"));
    CHECK(!strcmp((ld_format_value(b, sizeof b, 999999999.4), b), "999999999.4"));
    CHECK(!strcmp((ld_format_value(b, sizeof b, 999999999.5), b), "999999999.5"));
}

static void test_format_value_short(void)
{
    static const struct { double v; const char *s; } t[] = {
        { 0, "0" }, { 42, "42" }, { -3, "-3" }, { 0.5, "0.5" }, { -0.04, "0" }, { 999, "999" }, { 999.9, "999.9" },
        { 999.94, "999.9" }, { 999.95, "1k" }, { 1000, "1k" }, { 1234, "1.2k" }, { 12345, "12.3k" }, { 123456, "123.5k" }, { 123000, "123k" },
        { 999949, "999.9k" }, { 999950, "1M" }, { 999960, "1M" }, { 1e6, "1M" }, { 1234567, "1.2M" }, { 12345678, "12.3M" },
        { 123456789, "123.5M" }, { 999999999, "1G" }, { 1.5e9, "1.5G" }, { 1.5e11, "150G" }, { 999.94e9, "999.9G" },
        { -1234, "-1.2k" }, { -999960, "-1M" }, { -123456789, "-123.5M" }, { -1.5e9, "-1.5G" },
        { 999.95e9, "--" }, { 1e12, "--" }, { -1e12, "--" }, { 1e300, "--" },
        { 0.0 / 0.0, "--" }, { 1.0 / 0.0, "--" }, { -1.0 / 0.0, "--" },
    };
    char b[16];
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        size_t n = ld_format_value_short(b, sizeof b, t[i].v);
        if (strcmp(b, t[i].s) || n != strlen(t[i].s)) {
            printf("short %g -> '%s' (want '%s')\n", t[i].v, b, t[i].s);
        }
        CHECK(!strcmp(b, t[i].s) && n == strlen(t[i].s));
        CHECK(strlen(b) <= 7);
    }
    CHECK(ld_format_value_short(b, 3, 12345) == 2 && !strcmp(b, "12"));   /* truncated, still terminated */
    CHECK(ld_format_value_short(b, 1, 5000) == 0 && b[0] == 0);
    CHECK(ld_format_value_short(NULL, 4, 5) == 0 && ld_format_value_short(b, 0, 5) == 0);
}

int main(void)
{
    test_side_slots();
    test_bar_fill();
    test_format_value();
    test_format_value_short();
    test_ws_prefix();
    test_pkt_header();
    test_pkt_parse();
    test_decoders();
    test_touch();
    test_rx_basic();
    test_rx_max_and_split();
    test_roundtrip();
    printf("proto: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
