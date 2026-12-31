/*
 * Host tests of the pure pclink layers: crypto primitives, WebSocket framing, pairing record, ui reassembly / overlay
 * store, argument validation. The protocol-level tests (interop vectors, malformed / replayed / oversized input) are
 * in test_pclink_proto.c. Plain CHECK (works with -DNDEBUG).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "pl_core.h"
#include "pl_crypto.h"
#include "pl_proto.h"
#include "pl_token.h"
#include "pl_ui.h"
#include "pl_ws.h"
#include "test_util.h"
#include "cJSON.h"
#include "../../config/default_config.h"

int g_checks, g_fail;

static void hexeq(const uint8_t *d, size_t n, const char *want, int line)
{
    char h[256];
    pl_hex(d, n, h);
    g_checks++;
    if (strcmp(h, want) != 0) {
        g_fail++;
        fprintf(stderr, "FAIL line %d: got %s want %s\n", line, h, want);
    }
}
#define HEXEQ(d, n, want) hexeq((d), (n), (want), __LINE__)

static void test_sha256(void)
{
    uint8_t o[32];
    pl_sha256("", 0, o);
    HEXEQ(o, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    pl_sha256("abc", 3, o);
    HEXEQ(o, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const char *m2 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    pl_sha256(m2, strlen(m2), o);
    HEXEQ(o, 32, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    /* incremental in odd pieces == one shot, around the 55/56/63/64/65 byte padding boundaries */
    uint8_t big[300];
    for (size_t i = 0; i < sizeof(big); i++) {
        big[i] = (uint8_t)(i * 7 + 3);
    }
    for (size_t n = 0; n <= 130; n++) {
        uint8_t a[32], b[32];
        pl_sha256(big, n, a);
        pl_sha256_t c;
        pl_sha256_init(&c);
        for (size_t off = 0; off < n;) {
            size_t k = (off % 5) + 1;
            if (k > n - off) {
                k = n - off;
            }
            pl_sha256_update(&c, big + off, k);
            off += k;
        }
        pl_sha256_final(&c, b);
        CHECK(memcmp(a, b, 32) == 0);
    }
    /* one million 'a' (FIPS 180-4) */
    pl_sha256_t c;
    pl_sha256_init(&c);
    char blk[1000];
    memset(blk, 'a', sizeof(blk));
    for (int i = 0; i < 1000; i++) {
        pl_sha256_update(&c, blk, sizeof(blk));
    }
    pl_sha256_final(&c, o);
    HEXEQ(o, 32, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

static void test_hmac(void)
{
    uint8_t o[32], key[131];
    /* RFC 4231 cases 1, 2, 3, 4, 6, 7 */
    memset(key, 0x0b, 20);
    pl_hmac_sha256(key, 20, "Hi There", 8, o);
    HEXEQ(o, 32, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    pl_hmac_sha256((const uint8_t *)"Jefe", 4, "what do ya want for nothing?", 28, o);
    HEXEQ(o, 32, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    uint8_t d[50];
    memset(key, 0xaa, 20);
    memset(d, 0xdd, 50);
    pl_hmac_sha256(key, 20, d, 50, o);
    HEXEQ(o, 32, "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");
    for (int i = 0; i < 25; i++) {
        key[i] = (uint8_t)(i + 1);
    }
    memset(d, 0xcd, 50);
    pl_hmac_sha256(key, 25, d, 50, o);
    HEXEQ(o, 32, "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b");
    memset(key, 0xaa, 131);
    const char *t6 = "Test Using Larger Than Block-Size Key - Hash Key First";
    pl_hmac_sha256(key, 131, t6, strlen(t6), o);
    HEXEQ(o, 32, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
    const char *t7 = "This is a test using a larger than block-size key and a larger than block-size data. The key needs to be hashed before being used by the HMAC algorithm.";
    pl_hmac_sha256(key, 131, t7, strlen(t7), o);
    HEXEQ(o, 32, "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2");
    pl_hmac_sha256(NULL, 0, "x", 1, o);     /* empty key is legal */

    CHECK(pl_ct_eq("abcd", "abcd", 4));
    CHECK(!pl_ct_eq("abcd", "abce", 4));
    CHECK(pl_ct_eq("a", "b", 0));
    uint8_t w[4] = { 1, 2, 3, 4 };
    pl_wipe(w, 4);
    CHECK(w[0] == 0 && w[3] == 0);
}

static void test_sha1_b64_hex(void)
{
    uint8_t o[20];
    pl_sha1("abc", 3, o);
    HEXEQ(o, 20, "a9993e364706816aba3e25717850c26c9cd0d89d");
    pl_sha1("", 0, o);
    HEXEQ(o, 20, "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    const char *m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    pl_sha1(m, strlen(m), o);
    HEXEQ(o, 20, "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    char big[200];
    memset(big, 'a', sizeof(big));
    pl_sha1(big, 56, o);   /* length needs a second padding block */
    pl_sha1(big, 64, o);
    pl_sha1(big, 119, o);
    char acc[29];
    pl_ws_accept_for("dGhlIHNhbXBsZSBub25jZQ==", acc);   /* RFC 6455 1.3 */
    CHECK(strcmp(acc, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0);

    /* base64 (RFC 4648 section 10) */
    static const struct { const char *raw, *enc; } v[] = { { "", "" }, { "f", "Zg==" }, { "fo", "Zm8=" }, { "foo", "Zm9v" },
                                                        { "foob", "Zm9vYg==" }, { "fooba", "Zm9vYmE=" }, { "foobar", "Zm9vYmFy" } };
    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        char e[32];
        uint8_t d[32];
        size_t n = pl_b64_encode(v[i].raw, strlen(v[i].raw), e, sizeof(e));
        CHECK(n == strlen(v[i].enc) && strcmp(e, v[i].enc) == 0);
        int dn = pl_b64_decode(v[i].enc, strlen(v[i].enc), d, sizeof(d));
        CHECK(dn == (int)strlen(v[i].raw) && memcmp(d, v[i].raw, (size_t)dn) == 0);
    }
    char small[4];
    CHECK(pl_b64_encode("foo", 3, small, 4) == 0);      /* needs 5 */
    uint8_t d[8];
    static const char *const bad[] = { "Zg=", "Zg", "Z===", "====", "Zm9v\n", "Zm 9", "Zh==", "Zm9=", "Zg=A", "Zm9vYg==Zm9v", "Zm9*", "=Zm9", "Zg==Zg==" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(pl_b64_decode(bad[i], strlen(bad[i]), d, sizeof(d)) == -1);
    }
    CHECK(pl_b64_decode("Zm9vYmFy", 8, d, 5) == -1);    /* cap too small */
    CHECK(pl_b64_decode("Zm9vYmFy", 8, d, 6) == 6);
    CHECK(pl_b64_decode("Zg==", 4, d, 0) == -1);
    CHECK(pl_b64_max_decoded(8) == 6);

    char hx[9];
    uint8_t b[4] = { 0xde, 0xad, 0xbe, 0xef };
    pl_hex(b, 4, hx);
    CHECK(strcmp(hx, "deadbeef") == 0);
    uint8_t u[4];
    CHECK(pl_unhex("DEADbeef", 8, u, 4) && memcmp(u, b, 4) == 0);
    CHECK(!pl_unhex("deadbee", 7, u, 4) && !pl_unhex("deadbeeg", 8, u, 4) && !pl_unhex("deadbeef", 8, u, 3));

    CHECK(pl_crc32("123456789", 9) == 0xcbf43926u);
    CHECK(pl_crc32("", 0) == 0);
}

static void test_utf8(void)
{
    static const struct { const char *s; size_t n; bool ok; } t[] = {
        { "", 0, true }, { "abc", 3, true }, { "\xc3\xa9", 2, true }, { "\xe3\x81\x82", 3, true }, { "\xf0\x9f\x98\x80", 4, true },
        { "\x80", 1, false }, { "\xc0\x80", 2, false }, { "\xc1\xbf", 2, false }, { "\xe0\x80\x80", 3, false },
        { "\xed\xa0\x80", 3, false }, { "\xf0\x80\x80\x80", 4, false }, { "\xf4\x90\x80\x80", 4, false },
        { "\xf5\x80\x80\x80", 4, false }, { "\xe3\x81", 2, false }, { "\xe3\x81\x41", 3, false }, { "a\0b", 3, true },
        { "\xff", 1, false }, { "\xf4\x8f\xbf\xbf", 4, true }, { "\xed\x9f\xbf", 3, true },
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        CHECK(pl_utf8_valid(t[i].s, t[i].n) == t[i].ok);
    }
}

static void test_validators(void)
{
    const char *k1[] = { "ctrl", "shift", "m" };
    const char *k7[] = { "a", "b", "c", "d", "e", "f", "g" };
    const char *kbad[] = { "ctrl", "sh ift" };
    const char *kempty[] = { "" };
    const char *kl[] = { "12345678901234567" };
    const char *knull[] = { NULL };
    CHECK(pl_valid_hotkey(k1, 3) && !pl_valid_hotkey(k1, 0) && !pl_valid_hotkey(k7, 7) && pl_valid_hotkey(k7, 6));
    CHECK(!pl_valid_hotkey(kbad, 2) && !pl_valid_hotkey(kempty, 1) && !pl_valid_hotkey(kl, 1) && !pl_valid_hotkey(knull, 1));
    CHECK(!pl_valid_hotkey(NULL, 1));
    char big[2100];
    memset(big, 'x', sizeof(big));
    big[2048] = 0;
    CHECK(pl_valid_text("hello") && !pl_valid_text("") && !pl_valid_text(NULL) && pl_valid_text(big) && !(big[2048] = 'x', big[2049] = 0, pl_valid_text(big)));
    CHECK(!pl_valid_text("\xff"));
    CHECK(pl_valid_launch("https://example.com") && !pl_valid_launch("") && !pl_valid_launch("a\nb") && !pl_valid_launch("a\x7f") &&
          !pl_valid_launch("\xc2\x85") && !pl_valid_launch(NULL) && !pl_valid_launch("\xff"));
    memset(big, 'x', sizeof(big));
    big[1024] = 0;
    CHECK(pl_valid_launch(big));
    big[1024] = 'x';
    big[1025] = 0;
    CHECK(!pl_valid_launch(big));
    CHECK(pl_valid_media("mute") && pl_valid_media("play_pause") && !pl_valid_media("Mute") && !pl_valid_media("") && !pl_valid_media(NULL));
    /* REQ-0064: what the agent says about the volume. Anything else than a whole 0..100 shows no number */
    static const char *const vol_bad[] = { "", " ", "-1", "+5", "101", "1000", "007", "00", "5%", "4.5", " 5", "5 ", "x", "0x1", "99999999999999999999" };
    for (size_t i = 0; i < sizeof(vol_bad) / sizeof(vol_bad[0]); i++) {
        CHECK(pl_volume(vol_bad[i]) == -1);
    }
    CHECK(pl_volume("0") == 0 && pl_volume("7") == 7 && pl_volume("42") == 42 && pl_volume("100") == 100);
    CHECK(pl_valid_run_id("lock.screen_1-x") && !pl_valid_run_id("") && !pl_valid_run_id("a b") && !pl_valid_run_id("../x") && !pl_valid_run_id(NULL));
    memset(big, 'a', 65);
    big[65] = 0;
    CHECK(!pl_valid_run_id(big) && !pl_valid_dev_id(big));
    big[64] = 0;
    CHECK(pl_valid_run_id(big) && pl_valid_dev_id(big));
    CHECK(pl_valid_dev_id("ld-0123456789ab") && !pl_valid_dev_id("a b") && !pl_valid_dev_id("a\"b") && !pl_valid_dev_id("a\\b") &&
          !pl_valid_dev_id("") && !pl_valid_dev_id(NULL) && !pl_valid_dev_id("a\x7f") && !pl_valid_dev_id("\xc3\xa9"));
    CHECK(pl_label_valid("MUTED", 5) && pl_label_valid("", 0) && !pl_label_valid("a\tb", 3) && !pl_label_valid("\xc2\x85", 2) &&
          pl_label_valid("\xc2\xa0", 2) && !pl_label_valid("a\x7f", 2) && !pl_label_valid("\xff", 1));
    memset(big, 'a', 40);
    CHECK(pl_label_valid(big, 32) && !pl_label_valid(big, 33));
    uint8_t c[3];
    CHECK(pl_color_parse("#cc0000", c) && c[0] == 0xcc && c[1] == 0 && pl_color_parse("#FFaa00", c) && c[1] == 0xaa);
    CHECK(!pl_color_parse("cc0000", c) && !pl_color_parse("#cc00", c) && !pl_color_parse("#cc00000", c) && !pl_color_parse("#gg0000", c) &&
          !pl_color_parse(NULL, c));
    CHECK(pl_ts_ok(1000, 1000) && pl_ts_ok(31000, 1000) && !pl_ts_ok(31001, 1000) && pl_ts_ok(1000, 31000) && !pl_ts_ok(1000, 31001));
    CHECK(strcmp(pl_err_name(PL_E_UI_HASH), "UI_HASH") == 0 && strcmp(pl_err_name(PL_E_COUNT), "INTERNAL") == 0 &&
          strcmp(pl_err_name(PL_OK), "OK") == 0 && strcmp(pl_err_name(PL_E_NO_CLOCK), "INTERNAL") == 0);
    CHECK(pl_err_from_name("UI_SEQ") == PL_E_UI_SEQ && pl_err_from_name("NOPE") == PL_E_INTERNAL && pl_err_from_name(NULL) == PL_E_INTERNAL);
}

/* ---- WebSocket ---- */

static void feed_all(pl_ws_rx_t *rx, const uint8_t *d, size_t n, size_t step, pl_ws_ev_t *evs, size_t *nev, size_t max)
{
    *nev = 0;
    size_t off = 0;
    while (off < n) {
        size_t k = n - off < step ? n - off : step;
        pl_ws_ev_t ev;
        size_t used = pl_ws_rx_feed(rx, d + off, k, &ev);
        off += used;
        if (ev) {
            if (*nev < max) {
                evs[(*nev)++] = ev;
            }
            if (ev >= PL_WS_EV_PROTO_ERR) {
                return;
            }
        } else if (used == 0) {
            return;
        }
    }
}

static size_t srv_frame(uint8_t *o, uint8_t b0, const void *p, size_t n)
{
    size_t k = 0;
    o[k++] = b0;
    if (n < 126) {
        o[k++] = (uint8_t)n;
    } else if (n < 65536) {
        o[k++] = 126;
        o[k++] = (uint8_t)(n >> 8);
        o[k++] = (uint8_t)n;
    } else {
        o[k++] = 127;
        for (int i = 7; i >= 0; i--) {
            o[k++] = (uint8_t)((uint64_t)n >> (8 * i));
        }
    }
    memcpy(o + k, p, n);
    return k + n;
}

static void test_ws_handshake(void)
{
    uint8_t key[16];
    for (int i = 0; i < 16; i++) {
        key[i] = (uint8_t)i;
    }
    char req[512], kb[25];
    size_t n = pl_ws_build_handshake(req, sizeof(req), "192.168.1.5:47800", "/", key, kb);
    CHECK(n > 0 && strstr(req, "GET / HTTP/1.1\r\n") == req && strstr(req, "Host: 192.168.1.5:47800\r\n") && strstr(req, "Sec-WebSocket-Version: 13\r\n"));
    CHECK(strstr(req, "Sec-WebSocket-Key: AAECAwQFBgcICQoLDA0ODw==\r\n") && strcmp(kb, "AAECAwQFBgcICQoLDA0ODw==") == 0);
    CHECK(pl_ws_build_handshake(req, 20, "h", "/", key, kb) == 0);
    char acc[29];
    pl_ws_accept_for(kb, acc);
    char resp[512];
    snprintf(resp, sizeof(resp), "HTTP/1.1 101 Switching Protocols\r\nconnection: Upgrade\r\nUPGRADE: WebSocket\r\nsec-websocket-accept: %s\r\n\r\nXY", acc);
    size_t used = 0;
    CHECK(pl_ws_check_handshake(resp, strlen(resp), kb, &used) == PL_WS_HS_OK && used == strlen(resp) - 2);
    CHECK(pl_ws_check_handshake(resp, strlen(resp), kb, NULL) == PL_WS_HS_OK);
    CHECK(pl_ws_check_handshake(resp, 20, kb, &used) == PL_WS_HS_NEED_MORE);
    CHECK(pl_ws_check_handshake(resp, 0, kb, &used) == PL_WS_HS_NEED_MORE);
    /* every proper prefix needs more; complete is OK */
    for (size_t l = 0; l < used; l++) {
        CHECK(pl_ws_check_handshake(resp, l, kb, NULL) == PL_WS_HS_NEED_MORE);
    }
    snprintf(resp, sizeof(resp), "HTTP/1.1 101 Switching Protocols\r\nConnection: keep-alive, Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Accept: %s\r\n\r\n", acc);
    CHECK(pl_ws_check_handshake(resp, strlen(resp), kb, NULL) == PL_WS_HS_OK);
    static const char *const badfmt[] = {
        "HTTP/1.1 200 OK\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Accept: %s\r\n\r\n",
        "HTTP/1.1 101 x\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Accept: WRONG%s\r\n\r\n",
        "HTTP/1.1 101 x\r\nConnection: close\r\nUpgrade: websocket\r\nSec-WebSocket-Accept: %s\r\n\r\n",
        "HTTP/1.1 101 x\r\nConnection: Upgrade\r\nUpgrade: h2c\r\nSec-WebSocket-Accept: %s\r\n\r\n",
        "HTTP/1.1 101 x\r\nUpgrade: websocket\r\nSec-WebSocket-Accept: %s\r\n\r\n",
        "HTTP/1.1 101 x\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n\r\n%s",
        "HTTP/1.1 101 x\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Extensions: permessage-deflate\r\nSec-WebSocket-Accept: %s\r\n\r\n",
        "HTTP/1.1 101 x\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Protocol: chat\r\nSec-WebSocket-Accept: %s\r\n\r\n",
        "HTTP/1.1 101 x\r\nbroken line\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Accept: %s\r\n\r\n",
        "HTTP/1.0 101 x\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Accept: %s\r\n\r\n",
        "HTTP/1.1 1019\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Accept: %s\r\n\r\n",
        "\r\n\r\n%s",
    };
    for (size_t i = 0; i < sizeof(badfmt) / sizeof(badfmt[0]); i++) {
        snprintf(resp, sizeof(resp), badfmt[i], acc);
        CHECK(pl_ws_check_handshake(resp, strlen(resp), kb, NULL) == PL_WS_HS_BAD);
    }
    /* headers that never end: BAD once PL_WS_MAX_HDR bytes arrived, NEED_MORE before */
    char junk[PL_WS_MAX_HDR + 64];
    memset(junk, 'a', sizeof(junk));
    memcpy(junk, "HTTP/1.1 101 x\r\n", 16);
    CHECK(pl_ws_check_handshake(junk, 500, kb, NULL) == PL_WS_HS_NEED_MORE);
    CHECK(pl_ws_check_handshake(junk, PL_WS_MAX_HDR, kb, NULL) == PL_WS_HS_BAD);
    /* a terminator beyond the limit is not honoured */
    memcpy(junk + PL_WS_MAX_HDR + 10, "\r\n\r\n", 4);
    CHECK(pl_ws_check_handshake(junk, sizeof(junk), kb, NULL) == PL_WS_HS_BAD);
}

static void test_ws_frames(void)
{
    uint8_t out[PL_WS_MAX_MSG + 16], mask[4] = { 1, 2, 3, 4 };
    size_t n = pl_ws_encode(out, sizeof(out), PL_WS_OP_TEXT, "hello", 5, mask);
    CHECK(n == 11 && out[0] == 0x81 && out[1] == 0x85 && memcmp(out + 2, mask, 4) == 0 && (out[6] ^ mask[0]) == 'h' && (out[10] ^ mask[0]) == 'o');
    CHECK(pl_ws_encode(out, 10, PL_WS_OP_TEXT, "hello", 5, mask) == 0);
    char big[PL_WS_MAX_MSG + 1];
    memset(big, 'a', sizeof(big));
    CHECK(pl_ws_encode(out, sizeof(out), PL_WS_OP_TEXT, big, 300, mask) == 308 && out[1] == (0x80 | 126) && out[2] == 1 && out[3] == 44);
    CHECK(pl_ws_encode(out, sizeof(out), PL_WS_OP_TEXT, big, PL_WS_MAX_MSG, mask) == PL_WS_MAX_MSG + 8);
    CHECK(pl_ws_encode(out, sizeof(out), PL_WS_OP_TEXT, big, PL_WS_MAX_MSG + 1, mask) == 0);
    CHECK(pl_ws_encode(out, 5, PL_WS_OP_PING, "", 0, mask) == 6 || pl_ws_encode(out, 5, PL_WS_OP_PING, "", 0, mask) == 0);

    pl_ws_rx_t *rx = calloc(1, sizeof(*rx));
    pl_ws_ev_t evs[8];
    size_t nev;
    uint8_t *f = malloc(16384), *f2 = malloc(16384);
    /* text frame, whole and byte-wise, plus two in one buffer */
    size_t a = srv_frame(f, 0x81, "{\"a\":1}", 7);
    size_t b = srv_frame(f + a, 0x81, "second", 6);
    for (size_t step = 1; step <= a + b; step += (step < 8 ? 1 : 7)) {
        pl_ws_rx_init(rx);
        size_t off = 0;
        int texts = 0;
        while (off < a + b) {
            pl_ws_ev_t ev;
            size_t k = (a + b - off) < step ? (a + b - off) : step;
            size_t used = pl_ws_rx_feed(rx, f + off, k, &ev);
            off += used;
            if (ev == PL_WS_EV_TEXT) {
                texts++;
                CHECK(texts == 1 ? (rx->msg_len == 7 && strcmp((char *)rx->msg, "{\"a\":1}") == 0) : (rx->msg_len == 6 && strcmp((char *)rx->msg, "second") == 0));
            } else if (!ev && !used) {
                break;
            }
        }
        CHECK(texts == 2);
    }
    /* 126-byte extended length and the maximum message */
    char payload[PL_WS_MAX_MSG + 1];
    memset(payload, 'q', sizeof(payload));
    for (size_t len = 126; len <= PL_WS_MAX_MSG; len += (len == 126 ? 3969 : 1)) {
        n = srv_frame(f, 0x81, payload, len);
        pl_ws_rx_init(rx);
        feed_all(rx, f, n, n, evs, &nev, 8);
        CHECK(nev == 1 && evs[0] == PL_WS_EV_TEXT && rx->msg_len == len);
    }
    /* too big: single frame (16-bit and 64-bit lengths) */
    n = srv_frame(f, 0x81, payload, PL_WS_MAX_MSG);
    f[2] = 0x10; f[3] = 0x01;   /* declares 4097 */
    pl_ws_rx_init(rx);
    feed_all(rx, f, n, n, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_TOO_BIG);
    { pl_ws_ev_t ev; CHECK(pl_ws_rx_feed(rx, f, 1, &ev) == 0 && ev == PL_WS_EV_TOO_BIG); }   /* stays dead */
    uint8_t huge[10] = { 0x81, 127, 0, 0, 0, 0, 0, 1, 0, 0 };
    pl_ws_rx_init(rx);
    feed_all(rx, huge, 10, 10, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_TOO_BIG);
    uint8_t huge2[10] = { 0x81, 127, 0x80, 0, 0, 0, 0, 0, 0, 0 };
    pl_ws_rx_init(rx);
    feed_all(rx, huge2, 10, 10, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_PROTO_ERR);
    /* fragmented: text(fin=0) + cont + cont(fin) with a ping in between; total too big via fragments */
    size_t o = srv_frame(f, 0x01, "ab", 2);
    o += srv_frame(f + o, 0x89, "pp", 2);
    o += srv_frame(f + o, 0x00, "cd", 2);
    o += srv_frame(f + o, 0x80, "ef", 2);
    pl_ws_rx_init(rx);
    feed_all(rx, f, o, 3, evs, &nev, 8);
    CHECK(nev == 2 && evs[0] == PL_WS_EV_PING && evs[1] == PL_WS_EV_TEXT && rx->msg_len == 6 && memcmp(rx->msg, "abcdef", 6) == 0);
    n = srv_frame(f, 0x01, payload, 3000);
    n += srv_frame(f + n, 0x80, payload, 1200);
    pl_ws_rx_init(rx);
    feed_all(rx, f, n, n, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_TOO_BIG);
    /* control frames */
    n = srv_frame(f, 0x89, "xyz", 3);
    pl_ws_rx_init(rx);
    feed_all(rx, f, n, 1, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_PING && rx->ctl_len == 3 && memcmp(rx->ctl_buf, "xyz", 3) == 0);
    n = srv_frame(f, 0x8a, "", 0);
    pl_ws_rx_init(rx);
    feed_all(rx, f, n, 1, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_PONG);
    n = srv_frame(f, 0x88, "\x03\xe8", 2);
    pl_ws_rx_init(rx);
    feed_all(rx, f, n, n, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_CLOSE && rx->ctl_len == 2);
    n = srv_frame(f, 0x82, "bin", 3);
    pl_ws_rx_init(rx);
    feed_all(rx, f, n, n, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_BINARY);
    /* protocol errors */
    struct { uint8_t b0; uint8_t b1; const char *what; } bad[] = {
        { 0xc1, 0, "rsv1" }, { 0xa1, 0, "rsv2" }, { 0x91, 0, "rsv3" }, { 0x03, 0, "reserved data opcode" }, { 0x0b, 0, "reserved ctl opcode" },
        { 0x80, 0, "continuation without start" }, { 0x09, 0, "fragmented control" }, { 0x81, 0x80, "masked server frame" },
        { 0x89, 126, "ctl with 16-bit length" }, { 0x89, 126, "x" },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        uint8_t fr[8] = { bad[i].b0, bad[i].b1, 0, 0, 0, 0, 0, 0 };
        pl_ws_rx_init(rx);
        feed_all(rx, fr, 8, 8, evs, &nev, 8);
        CHECK(nev == 1 && evs[0] == PL_WS_EV_PROTO_ERR);
    }
    n = srv_frame(f, 0x01, "ab", 2);
    n += srv_frame(f + n, 0x81, "cd", 2);      /* new data frame while a fragmented message is open */
    pl_ws_rx_init(rx);
    feed_all(rx, f, n, n, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_PROTO_ERR);
    n = srv_frame(f, 0x81, "\xff\xfe", 2);       /* invalid UTF-8 */
    pl_ws_rx_init(rx);
    feed_all(rx, f, n, n, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_PROTO_ERR);
    n = srv_frame(f2, 0x89, payload, 126);       /* control payload > 125 using the 7-bit field is impossible: 126 means ext */
    f2[1] = 125 + 1;                              /* 126 -> extended length, rejected for control frames */
    pl_ws_rx_init(rx);
    feed_all(rx, f2, n, n, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_PROTO_ERR);
    free(rx);
    free(f);
    free(f2);
}

/* ---- pairing record ---- */

static pl_pairing_t sample_pairing(void)
{
    pl_pairing_t p;
    memset(&p, 0, sizeof(p));
    strcpy(p.dev_id, "ld-0123456789ab");
    strcpy(p.agent_id, "0123456789abcdef");
    strcpy(p.agent_name, "desk");
    strcpy(p.host, "192.168.1.20");
    p.port = 47800;
    for (int i = 0; i < 32; i++) {
        p.token[i] = (uint8_t)(0xa0 + i);
    }
    return p;
}

static void test_token(void)
{
    pl_pairing_t p = sample_pairing(), q;
    uint8_t rec[PL_TOKFILE_SIZE];
    CHECK(pl_tokrec_encode(&p, rec));
    CHECK(pl_tokrec_decode(rec, sizeof(rec), &q) && memcmp(&p, &q, sizeof(p)) == 0);
    CHECK(!pl_tokrec_decode(rec, sizeof(rec) - 1, &q) && !pl_tokrec_decode(rec, 0, &q));
    /* any single-bit corruption anywhere is rejected (CRC, structure) */
    for (size_t i = 0; i < sizeof(rec); i++) {
        uint8_t c[PL_TOKFILE_SIZE];
        memcpy(c, rec, sizeof(c));
        c[i] ^= 0x10;
        CHECK(!pl_tokrec_decode(c, sizeof(c), &q));
    }
    /* well-formed CRC but forbidden content: re-encode through a tampered copy with a fixed CRC */
    pl_pairing_t bad = p;
    strcpy(bad.dev_id, "a b");
    CHECK(!pl_tokrec_encode(&bad, rec) && !pl_pairing_valid(&bad));
    bad = p; bad.agent_id[0] = 0; CHECK(!pl_pairing_valid(&bad));
    bad = p; strcpy(bad.agent_id, "a/b"); CHECK(!pl_pairing_valid(&bad));
    bad = p; strcpy(bad.host, "a b"); CHECK(!pl_pairing_valid(&bad));
    bad = p; strcpy(bad.agent_name, "a\tb"); CHECK(!pl_pairing_valid(&bad));
    bad = p; bad.host[0] = 0; CHECK(pl_pairing_valid(&bad));
    CHECK(pl_agent_id_valid("abc-_9") && !pl_agent_id_valid("") && !pl_agent_id_valid(NULL) && !pl_agent_id_valid("a.b"));
    char l33[40];
    memset(l33, 'a', 33);
    l33[33] = 0;
    CHECK(!pl_agent_id_valid(l33) && pl_host_valid("") && pl_host_valid("host-1.local") && pl_host_valid(l33));
    CHECK(!pl_host_valid("a_b"));
    {
        char h64[70];
        memset(h64, 'h', 64);
        h64[64] = 0;
        CHECK(!pl_host_valid(h64));
    }
    /* fields with hidden bytes after the terminator are refused even with a valid CRC */
    pl_tokrec_encode(&p, rec);
    uint8_t c[PL_TOKFILE_SIZE];
    memcpy(c, rec, sizeof(c));
    c[8 + 10] = 'Z';           /* dev_id: "ld-0123456789ab" is 15 chars, bytes after are zero */
    uint32_t crc = pl_crc32(c, PL_TOKFILE_SIZE - 4);
    for (int i = 0; i < 4; i++) {
        c[PL_TOKFILE_SIZE - 4 + i] = (uint8_t)(crc >> (8 * i));
    }
    CHECK(pl_tokrec_decode(c, sizeof(c), &q) && q.dev_id[10] == 'Z');   /* a valid edit with a fixed CRC is accepted */
    c[8 + 20] = 'Z';           /* non-zero byte after the NUL terminator */
    crc = pl_crc32(c, PL_TOKFILE_SIZE - 4);
    for (int i = 0; i < 4; i++) {
        c[PL_TOKFILE_SIZE - 4 + i] = (uint8_t)(crc >> (8 * i));
    }
    CHECK(!pl_tokrec_decode(c, sizeof(c), &q));

    /* file operations */
    char dir[] = "/tmp/pltokXXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char path[128], tmp[140];
    snprintf(path, sizeof(path), "%s/pclink.tok", dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    CHECK(pl_tokfile_load(path, &q) == 1);
    CHECK(pl_tokfile_save(path, &p) == 0);
    struct stat st;
    CHECK(stat(path, &st) == 0 && st.st_size == PL_TOKFILE_SIZE && stat(tmp, &st) != 0);
    CHECK(pl_tokfile_load(path, &q) == 0 && memcmp(&p, &q, sizeof(p)) == 0);
    pl_pairing_t p2 = p;
    strcpy(p2.agent_name, "laptop");
    p2.token[0] ^= 0xff;
    CHECK(pl_tokfile_save(path, &p2) == 0 && pl_tokfile_load(path, &q) == 0 && strcmp(q.agent_name, "laptop") == 0);
    /* a failed save (invalid record / unwritable dir) keeps the previous file */
    bad = p;
    strcpy(bad.dev_id, "no no");
    CHECK(pl_tokfile_save(path, &bad) == -1 && pl_tokfile_load(path, &q) == 0 && strcmp(q.agent_name, "laptop") == 0);
    char nodir[160];
    snprintf(nodir, sizeof(nodir), "%s/missing/pclink.tok", dir);
    CHECK(pl_tokfile_save(nodir, &p) == -1);
    char longp[200];
    memset(longp, 'x', sizeof(longp));
    longp[199] = 0;
    CHECK(pl_tokfile_save(longp, &p) == -1 && pl_tokfile_delete(longp) == -1);
    /* corrupt / truncated / oversized files */
    FILE *f = fopen(path, "wb");
    fwrite("short", 1, 5, f);
    fclose(f);
    CHECK(pl_tokfile_load(path, &q) == -1);
    f = fopen(path, "wb");
    fwrite(rec, 1, PL_TOKFILE_SIZE, f);
    fputc(0, f);
    fclose(f);
    CHECK(pl_tokfile_load(path, &q) == -1);
    CHECK(pl_tokfile_load(dir, &q) == -1);            /* a directory */
    /* leftover tmp is removed with the record */
    f = fopen(tmp, "wb");
    fclose(f);
    CHECK(pl_tokfile_delete(path) == 0 && stat(path, &st) != 0 && stat(tmp, &st) != 0);
    CHECK(pl_tokfile_delete(path) == 0);
    rmdir(dir);
}

/* ---- reassembly / overlay ---- */

static pl_msg_t ui_msg(uint32_t seq, bool knob, uint32_t id, uint32_t size, const uint8_t *img, const char *fmt, uint32_t w, uint32_t h)
{
    pl_msg_t m;
    memset(&m, 0, sizeof(m));
    m.kind = PL_MSG_UI;
    m.u.ui.seq = seq;
    m.u.ui.target.is_knob = knob;
    m.u.ui.target.id = id;
    m.u.ui.has_label = true;
    strcpy(m.u.ui.label, "L");
    m.u.ui.has_image = size != 0 || fmt != NULL;
    if (m.u.ui.has_image) {
        strcpy(m.u.ui.format, fmt ? fmt : "rgb565");
        m.u.ui.w = w;
        m.u.ui.h = h;
        m.u.ui.size = size;
        if (img) {
            pl_sha256(img, size, m.u.ui.sha256);
        }
    }
    return m;
}

static pl_msg_t chunk_msg(uint32_t seq, uint32_t off, size_t len, bool last)
{
    pl_msg_t m;
    memset(&m, 0, sizeof(m));
    m.kind = PL_MSG_UI_CHUNK;
    m.u.chunk.seq = seq;
    m.u.chunk.offset = off;
    m.u.chunk.len = len;
    m.u.chunk.last = last;
    return m;
}

static void test_reasm_overlay(void)
{
    pl_reasm_t r;
    pl_update_t u;
    bool done;
    uint8_t *img = malloc(PL_KEY_IMG_BYTES);
    for (size_t i = 0; i < PL_KEY_IMG_BYTES; i++) {
        img[i] = (uint8_t)(i * 13);
    }
    pl_reasm_init(&r);
    /* text-only */
    pl_msg_t m = ui_msg(1, false, 3, 0, NULL, NULL, 0, 0);
    m.u.ui.has_image = false;
    CHECK(pl_reasm_ui(&r, &m, 1000, &u, &done) == PL_OK && done && u.has_label && u.img == NULL && u.target.id == 3);
    /* bad target / label / image parameters */
    m = ui_msg(2, false, 12, 0, NULL, NULL, 0, 0); m.u.ui.has_image = false;
    CHECK(pl_reasm_ui(&r, &m, 1000, &u, &done) == PL_E_UI_BAD_TARGET && !done);
    m = ui_msg(2, true, 6, 0, NULL, NULL, 0, 0); m.u.ui.has_image = false;
    CHECK(pl_reasm_ui(&r, &m, 1000, &u, &done) == PL_E_UI_BAD_TARGET);
    m = ui_msg(2, false, 1, 0, NULL, NULL, 0, 0); m.u.ui.has_image = false; strcpy(m.u.ui.label, "a\nb");
    CHECK(pl_reasm_ui(&r, &m, 1000, &u, &done) == PL_E_BAD_REQUEST);
    m = ui_msg(2, false, 1, 0, NULL, NULL, 0, 0); m.u.ui.has_image = false;
    m.kind = PL_MSG_STATE;
    CHECK(pl_reasm_ui(&r, &m, 1000, &u, &done) == PL_E_BAD_REQUEST);
    CHECK(pl_reasm_chunk(&r, &m, img, 1000, &u, &done) == PL_E_BAD_REQUEST);
    struct { uint32_t size; const char *fmt; uint32_t w, h; bool knob; pl_err_t want; } cases[] = {
        { 0, "rgb565", 90, 90, false, PL_E_UI_TOO_LARGE },
        { 32769, "rgb565", 90, 90, false, PL_E_UI_TOO_LARGE },
        { 16200, "rgb565", 90, 89, false, PL_E_UI_BAD_IMAGE },
        { 16200, "rgb565", 60, 90, false, PL_E_UI_BAD_IMAGE },
        { 16200, "rgb565", 90, 90, true, PL_E_UI_BAD_IMAGE },
        { 16199, "rgb565", 90, 90, false, PL_E_UI_BAD_IMAGE },
        { 16200, "png", 90, 90, false, PL_E_UI_BAD_IMAGE },
        { 100, "png", 90, 90, false, PL_E_UI_BAD_IMAGE },
        { 100, "gif", 90, 90, false, PL_E_BAD_REQUEST },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        m = ui_msg(5, cases[i].knob, 1, cases[i].size, NULL, cases[i].fmt, cases[i].w, cases[i].h);
        m.u.ui.size = cases[i].size;
        CHECK(pl_reasm_ui(&r, &m, 1000, &u, &done) == cases[i].want && !done && pl_reasm_pending(&r) == 0);
    }
    /* a complete transfer in 2048-byte chunks, with the last short one */
    m = ui_msg(7, false, 3, PL_KEY_IMG_BYTES, img, "rgb565", 90, 90);
    CHECK(pl_reasm_ui(&r, &m, 2000, &u, &done) == PL_OK && !done && pl_reasm_pending(&r) == 1);
    uint32_t off = 0;
    pl_err_t e = PL_OK;
    while (off < PL_KEY_IMG_BYTES) {
        size_t k = PL_KEY_IMG_BYTES - off > PL_CHUNK_MAX ? PL_CHUNK_MAX : PL_KEY_IMG_BYTES - off;
        pl_msg_t c = chunk_msg(7, off, k, off + k == PL_KEY_IMG_BYTES);
        e = pl_reasm_chunk(&r, &c, img + off, 2100, &u, &done);
        CHECK(e == PL_OK && done == (off + k == PL_KEY_IMG_BYTES));
        off += (uint32_t)k;
    }
    CHECK(done && u.img && u.img_len == PL_KEY_IMG_BYTES && memcmp(u.img, img, PL_KEY_IMG_BYTES) == 0 && pl_reasm_pending(&r) == 0);

    /* overlay store */
    pl_ov_t ov;
    pl_ov_init(&ov);
    pl_ov_view_t v;
    uint8_t *copy = malloc(PL_KEY_IMG_BYTES);
    CHECK(!pl_ov_get(&ov, false, 3, &v, copy, PL_KEY_IMG_BYTES) && !v.active);
    CHECK(pl_ov_apply(&ov, &u) == PL_OK && u.img == NULL);
    CHECK(pl_ov_get(&ov, false, 3, &v, copy, PL_KEY_IMG_BYTES) && v.active && v.has_img && v.has_label && memcmp(copy, img, PL_KEY_IMG_BYTES) == 0);
    uint32_t g1 = v.gen;
    CHECK(pl_ov_get(&ov, false, 3, &v, NULL, 0) && !v.has_img);
    CHECK(pl_ov_get(&ov, false, 3, &v, copy, 10) && !v.has_img);
    CHECK(!pl_ov_get(&ov, true, 3, &v, copy, PL_KEY_IMG_BYTES) && !pl_ov_get(&ov, false, 12, &v, NULL, 0) && !pl_ov_get(&ov, true, 6, &v, NULL, 0));
    /* replacing keeps nothing of the old image and bumps the generation */
    pl_update_t t2;
    memset(&t2, 0, sizeof(t2));
    t2.target.id = 3;
    t2.has_bg = true;
    t2.bg[0] = 9;
    CHECK(pl_ov_apply(&ov, &t2) == PL_OK);
    CHECK(pl_ov_get(&ov, false, 3, &v, copy, PL_KEY_IMG_BYTES) && !v.has_img && v.has_bg && !v.has_label && v.gen != g1);
    t2.target.id = 12;
    CHECK(pl_ov_apply(&ov, &t2) == PL_E_UI_BAD_TARGET);
    t2.target.is_knob = true;
    t2.target.id = 5;
    CHECK(pl_ov_apply(&ov, &t2) == PL_OK && pl_ov_get(&ov, true, 5, &v, NULL, 0));
    t2.target.id = 6;
    CHECK(pl_ov_apply(&ov, &t2) == PL_E_UI_BAD_TARGET);
    pl_target_t tt = { false, 3 };
    CHECK(pl_ov_clear(&ov, &tt) && !pl_ov_clear(&ov, &tt));
    tt.id = 99;
    CHECK(!pl_ov_clear(&ov, &tt));
    CHECK(pl_ov_clear_all(&ov) == 1 && pl_ov_clear_all(&ov) == 0);
    uint32_t w, h;
    tt.is_knob = true;
    pl_target_image_size(&tt, &w, &h);
    CHECK(w == 60 && h == 90);
    tt.is_knob = false;
    pl_target_image_size(&tt, &w, &h);
    CHECK(w == 90 && h == 90);

    /* chunk protocol violations drop the transfer */
    struct { const char *what; uint32_t seq, off; size_t len; bool last; pl_err_t want; } bad[] = {
        { "unknown seq", 99, 0, 100, false, PL_E_UI_SEQ },
        { "wrong offset", 7, 2048, 100, false, PL_E_UI_SEQ },
        { "empty", 7, 0, 0, false, PL_E_UI_SEQ },
        { "over chunk max", 7, 0, 2049, false, PL_E_UI_SEQ },
        { "premature last", 7, 0, 100, true, PL_E_UI_SEQ },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        m = ui_msg(7, false, 3, PL_KEY_IMG_BYTES, img, "rgb565", 90, 90);
        CHECK(pl_reasm_ui(&r, &m, 3000, &u, &done) == PL_OK);
        pl_msg_t c = chunk_msg(bad[i].seq, bad[i].off, bad[i].len, bad[i].last);
        CHECK(pl_reasm_chunk(&r, &c, img, 3000, &u, &done) == bad[i].want);
        if (bad[i].seq == 7) {
            CHECK(pl_reasm_pending(&r) == 0);
        }
        pl_reasm_reset(&r);
    }
    /* declared size smaller than the data sent -> UI_TOO_LARGE; last flag missing at the end -> UI_SEQ; wrong hash */
    m = ui_msg(8, true, 1, PL_KNOB_IMG_BYTES, img, "rgb565", 60, 90);
    CHECK(pl_reasm_ui(&r, &m, 3000, &u, &done) == PL_OK);
    off = 0;
    while (off + PL_CHUNK_MAX < PL_KNOB_IMG_BYTES) {
        pl_msg_t c = chunk_msg(8, off, PL_CHUNK_MAX, false);
        CHECK(pl_reasm_chunk(&r, &c, img + off, 3000, &u, &done) == PL_OK && !done);
        off += PL_CHUNK_MAX;
    }
    pl_msg_t c = chunk_msg(8, off, PL_KNOB_IMG_BYTES - off + 1, true);     /* one byte too many */
    CHECK(pl_reasm_chunk(&r, &c, img + off, 3000, &u, &done) == PL_E_UI_TOO_LARGE && pl_reasm_pending(&r) == 0);
    m = ui_msg(8, true, 1, PL_KNOB_IMG_BYTES, img, "rgb565", 60, 90);
    CHECK(pl_reasm_ui(&r, &m, 3000, &u, &done) == PL_OK);
    for (off = 0; off + PL_CHUNK_MAX < PL_KNOB_IMG_BYTES; off += PL_CHUNK_MAX) {
        pl_msg_t cc = chunk_msg(8, off, PL_CHUNK_MAX, false);
        CHECK(pl_reasm_chunk(&r, &cc, img + off, 3000, &u, &done) == PL_OK);
    }
    c = chunk_msg(8, off, PL_KNOB_IMG_BYTES - off, false);      /* complete but `last` unset */
    CHECK(pl_reasm_chunk(&r, &c, img + off, 3000, &u, &done) == PL_E_UI_SEQ);
    m = ui_msg(8, true, 1, PL_KNOB_IMG_BYTES, img, "rgb565", 60, 90);
    m.u.ui.sha256[0] ^= 1;
    CHECK(pl_reasm_ui(&r, &m, 3000, &u, &done) == PL_OK);
    for (off = 0; off + PL_CHUNK_MAX < PL_KNOB_IMG_BYTES; off += PL_CHUNK_MAX) {
        pl_msg_t cc = chunk_msg(8, off, PL_CHUNK_MAX, false);
        CHECK(pl_reasm_chunk(&r, &cc, img + off, 3000, &u, &done) == PL_OK);
    }
    c = chunk_msg(8, off, PL_KNOB_IMG_BYTES - off, true);
    CHECK(pl_reasm_chunk(&r, &c, img + off, 3000, &u, &done) == PL_E_UI_HASH && !done && u.img == NULL && pl_reasm_pending(&r) == 0);

    /* timeout: a transfer is dropped after 5 s; a clock that went backwards also drops it */
    m = ui_msg(9, false, 0, PL_KEY_IMG_BYTES, img, "rgb565", 90, 90);
    CHECK(pl_reasm_ui(&r, &m, 10000, &u, &done) == PL_OK);
    c = chunk_msg(9, 0, 100, false);
    CHECK(pl_reasm_chunk(&r, &c, img, 15000, &u, &done) == PL_OK);      /* exactly 5 s: still alive */
    c = chunk_msg(9, 100, 100, false);
    CHECK(pl_reasm_chunk(&r, &c, img, 15001, &u, &done) == PL_E_UI_SEQ && pl_reasm_pending(&r) == 0);
    CHECK(pl_reasm_ui(&r, &m, 10000, &u, &done) == PL_OK);
    pl_reasm_expire(&r, 9000);
    CHECK(pl_reasm_pending(&r) == 0);
    /* a new ui for the same target replaces the pending one; different targets coexist; a 3rd evicts the oldest */
    m = ui_msg(10, false, 1, PL_KEY_IMG_BYTES, img, "rgb565", 90, 90);
    CHECK(pl_reasm_ui(&r, &m, 20000, &u, &done) == PL_OK);
    m = ui_msg(11, false, 1, PL_KEY_IMG_BYTES, img, "rgb565", 90, 90);
    CHECK(pl_reasm_ui(&r, &m, 20001, &u, &done) == PL_OK && pl_reasm_pending(&r) == 1);
    m = ui_msg(12, false, 2, PL_KEY_IMG_BYTES, img, "rgb565", 90, 90);
    CHECK(pl_reasm_ui(&r, &m, 20002, &u, &done) == PL_OK && pl_reasm_pending(&r) == 2);
    m = ui_msg(13, false, 4, PL_KEY_IMG_BYTES, img, "rgb565", 90, 90);
    CHECK(pl_reasm_ui(&r, &m, 20003, &u, &done) == PL_OK && pl_reasm_pending(&r) == 2);
    c = chunk_msg(11, 0, 100, false);
    CHECK(pl_reasm_chunk(&r, &c, img, 20004, &u, &done) == PL_E_UI_SEQ);     /* seq 11 was the oldest and got evicted */
    pl_reasm_reset(&r);
    CHECK(pl_reasm_pending(&r) == 0);
    pl_update_free(&u);
    pl_ov_clear_all(&ov);
    free(copy);
    free(img);
}

/* REQ-0064: the knobs whose number is the volume of the PC */
static void test_volume_knob(void)
{
    static const struct { const char *cw, *ccw; bool volume; } T[] = {
        { "{'type':'pc','cmd':'media','action':'vol_up'}", "{'type':'pc','cmd':'media','action':'vol_down'}", true },
        { "{'type':'pc','cmd':'media','action':'vol_down'}", "{'type':'pc','cmd':'media','action':'vol_up'}", true },
        { "{'type':'pc','cmd':'media','action':'vol_up','target':'desk'}", NULL, true },
        { "{'type':'delay'}", "{'type':'pc','cmd':'media','action':'vol_down'}", true },
        { "{'type':'pc','cmd':'media','action':'next'}", "{'type':'pc','cmd':'media','action':'prev'}", false },
        { "{'type':'pc','cmd':'media','action':'mute'}", "{'type':'pc','cmd':'media','action':'mute'}", false },
        { "{'type':'pc','cmd':'run','action':'vol_up'}", "{'type':'mqtt','cmd':'media','action':'vol_down'}", false },
        { "{'type':'pc','cmd':'media','action':1}", "{'cmd':'media','action':'vol_up'}", false },
        { NULL, NULL, false },
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        cJSON *a[2];
        for (int j = 0; j < 2; j++) {
            char s[128];
            snprintf(s, sizeof(s), "%s", (j ? T[i].ccw : T[i].cw) ? (j ? T[i].ccw : T[i].cw) : "");
            for (char *p = s; *p; p++) {
                *p = *p == '\'' ? '"' : *p;
            }
            a[j] = cJSON_Parse(s);
        }
        CHECK((pl_is_volume_step(a[0]) || pl_is_volume_step(a[1])) == T[i].volume);
        cJSON_Delete(a[0]);
        cJSON_Delete(a[1]);
    }
    /* of the settings the firmware starts with: the "PC vol" knob and no other */
    cJSON *dc = cJSON_Parse(DEFAULT_CONFIG);
    const cJSON *page, *knob;
    int found = 0;
    cJSON_ArrayForEach(page, cJSON_GetObjectItem(dc, "pages")) {
        cJSON_ArrayForEach(knob, cJSON_GetObjectItem(page, "knobs")) {
            if (pl_is_volume_step(cJSON_GetObjectItem(knob, "cw")) || pl_is_volume_step(cJSON_GetObjectItem(knob, "ccw"))) {
                found++;
                CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(knob, "label")), "PC vol"));
            }
        }
    }
    CHECK(found == 1);
    cJSON_Delete(dc);
}

/* review hardening: hotkey names per spec section 6, UTF-8 cutting, agent name / id handling */
static void test_review_hardening(void)
{
    /* hotkey: the spec's named keys (any case, aliases), f1..f12, one non-control character; nothing else */
    const char *ok_names[] = { "ctrl", "Alt", "SHIFT", "meta", "control", "option", "opt", "cmd", "command", "win", "super",
                               "enter", "esc", "tab", "space", "backspace", "delete", "home", "end", "pageup", "pagedown",
                               "up", "down", "left", "right", "f1", "F9", "f10", "f12", "m", "M", "5", "/", "=", "-", ",", ".",
                               ";", "'", "[", "]", "\\", "`", "+", "\xc3\xa9", "\xe3\x81\x82", "\xf0\x9f\x98\x80" };
    for (size_t i = 0; i < sizeof(ok_names) / sizeof(ok_names[0]); i++) {
        const char *one[1] = { ok_names[i] };
        CHECK(pl_valid_hotkey(one, 1));
    }
    const char *bad_names[] = { "", "f0", "f13", "f100", "ff", "ab", "ctrl ", " ctrl", "sh ift", "esc\n", "\n", "\t", "\x1b", "\x7f",
                                "\xc2\x85", "\xc3", "\xc3\x28", "\xe3\x81", "\xc3\xa9\xc3\xa9", "ctrl_alt", "home1", "pgup", "f1x" };
    for (size_t i = 0; i < sizeof(bad_names) / sizeof(bad_names[0]); i++) {
        const char *one[1] = { bad_names[i] };
        CHECK(!pl_valid_hotkey(one, 1));
    }
    const char *comment[] = { "ctrl", "/" }, *zoom[] = { "ctrl", "=" }, *mix[] = { "ctrl", "ab" };
    CHECK(pl_valid_hotkey(comment, 2) && pl_valid_hotkey(zoom, 2) && !pl_valid_hotkey(mix, 2));

    /* REQ-0043: every "pc" action of the settings the firmware starts with */
    static const char *const fields[] = { "action", "cw", "ccw", "press" };
    cJSON *dc = cJSON_Parse(DEFAULT_CONFIG);
    const cJSON *page, *entry, *key;
    int found = 0;
    cJSON_ArrayForEach(page, cJSON_GetObjectItem(dc, "pages")) {
        for (int k = 0; k < 2; k++) {
            cJSON_ArrayForEach(entry, cJSON_GetObjectItem(page, k ? "knobs" : "keys")) {
                for (int f = 0; f < 4; f++) {
                    const cJSON *a = cJSON_GetObjectItem(entry, fields[f]);
                    const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(a, "type"));
                    if (!type || strcmp(type, "pc")) {
                        continue;
                    }
                    found++;
                    const char *names[7];
                    size_t n = 0;
                    cJSON_ArrayForEach(key, cJSON_GetObjectItem(a, "keys")) {
                        if (n < 7) {
                            names[n++] = cJSON_GetStringValue(key);
                        }
                    }
                    const char *cmd = cJSON_GetStringValue(cJSON_GetObjectItem(a, "cmd"));
                    CHECK(!strcmp(cmd, "media") ? pl_valid_media(cJSON_GetStringValue(cJSON_GetObjectItem(a, "action")))
                                                : !strcmp(cmd, "hotkey") && pl_valid_hotkey(names, n));
                }
            }
        }
    }
    CHECK(found > 20);
    cJSON_Delete(dc);

    /* UTF-8: cut on a character boundary */
    const char *jp = "\xe5\xa4\xaa\xe9\x83\x8e\xe3\x81\xae\xe3\x83\x87\xe3\x82\xb9\xe3\x82\xaf\xe3\x83\x88\xe3\x83\x83\xe3\x83\x97\xe3\x83\x91\xe3\x82\xbd\xe3\x82\xb3\xe3\x83\xb3";  /* 13 chars, 39 bytes */
    CHECK(strlen(jp) == 39 && pl_utf8_valid(jp, 39));
    CHECK(pl_utf8_trunc_len(jp, 32) == 30 && pl_utf8_trunc_len(jp, 39) == 39 && pl_utf8_trunc_len(jp, 3) == 3 && pl_utf8_trunc_len(jp, 2) == 0 &&
          pl_utf8_trunc_len("abc", 32) == 3 && pl_utf8_trunc_len("", 0) == 0 && pl_utf8_trunc_len("abc", 0) == 0);
    char buf[40];
    for (size_t cut = 1; cut < 39; cut++) {    /* snprintf() cuts anywhere: trim leaves valid UTF-8 and never grows the string */
        snprintf(buf, sizeof(buf), "%s", jp);
        buf[cut] = 0;
        pl_utf8_trim(buf);
        CHECK(pl_utf8_valid(buf, strlen(buf)) && strlen(buf) <= cut && strlen(buf) + 2 >= cut);
    }
    snprintf(buf, sizeof(buf), "%s", "ab\xf0\x9f\x98");      /* 3 of 4 bytes of an emoji */
    pl_utf8_trim(buf);
    CHECK(strcmp(buf, "ab") == 0);
    snprintf(buf, sizeof(buf), "%s", "ab\xf0\x9f\x98\x80");  /* complete: untouched */
    pl_utf8_trim(buf);
    CHECK(strlen(buf) == 6);
    buf[0] = 0;
    pl_utf8_trim(buf);
    CHECK(buf[0] == 0);

    /* agent name: always something pl_pairing_valid() accepts */
    char nm[33];
    CHECK(pl_name_fit(jp, nm) && strlen(nm) == 30 && pl_utf8_valid(nm, strlen(nm)));
    pl_agent_name_sanitize(jp, nm);
    CHECK(strlen(nm) == 30);
    pl_agent_name_sanitize("desk", nm);
    CHECK(strcmp(nm, "desk") == 0);
    pl_agent_name_sanitize("", nm);
    CHECK(strcmp(nm, "pc") == 0);
    pl_agent_name_sanitize("a\tb", nm);
    CHECK(strcmp(nm, "pc") == 0);
    pl_agent_name_sanitize("bad\xff", nm);
    CHECK(strcmp(nm, "pc") == 0);
    pl_agent_name_sanitize(NULL, nm);
    CHECK(strcmp(nm, "pc") == 0);
    CHECK(!pl_name_fit("x\x1b[0m", nm) && nm[0] == 0);
    char long65[66];
    memset(long65, 'a', 65);
    long65[65] = 0;
    pl_agent_name_sanitize(long65, nm);
    CHECK(strlen(nm) == 32);
    pl_pairing_t p;
    memset(&p, 0, sizeof(p));
    strcpy(p.dev_id, "ld-1");
    strcpy(p.agent_id, "agent-1");
    pl_agent_name_sanitize(jp, p.agent_name);
    CHECK(pl_pairing_valid(&p));
    CHECK(!pl_agent_id_valid("") && !pl_agent_id_valid("a b") && pl_agent_id_valid("0123456789abcdef"));
}


/* ---- PR #46 review round: WebSocket strictness, keep-alive scheduling, crypto failure contract ---- */

static void test_review_round2(void)
{
    pl_ws_rx_t *rx = calloc(1, sizeof(*rx));
    pl_ws_ev_t evs[8];
    size_t nev;
    uint8_t f[300];
    /* RFC 6455 5.2: the shortest length encoding only */
    uint8_t nm16[7] = { 0x81, 126, 0, 5, 'h', 'e', 'l' };               /* 3 of 5 bytes would follow; rejected before the payload */
    pl_ws_rx_init(rx);
    feed_all(rx, nm16, sizeof(nm16), sizeof(nm16), evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_PROTO_ERR);
    uint8_t nm16b[4] = { 0x81, 126, 0, 125 };                            /* 125 in the 16-bit form */
    pl_ws_rx_init(rx);
    feed_all(rx, nm16b, sizeof(nm16b), 1, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_PROTO_ERR);
    uint8_t nm64[10] = { 0x81, 127, 0, 0, 0, 0, 0, 0, 0x01, 0x2c };     /* 300 in the 64-bit form */
    pl_ws_rx_init(rx);
    feed_all(rx, nm64, sizeof(nm64), sizeof(nm64), evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_PROTO_ERR);
    uint8_t nm64b[10] = { 0x81, 127, 0, 0, 0, 0, 0, 0, 0xff, 0xff };    /* 65535 in the 64-bit form */
    pl_ws_rx_init(rx);
    feed_all(rx, nm64b, sizeof(nm64b), sizeof(nm64b), evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_PROTO_ERR);
    uint8_t pay126[126];
    memset(pay126, 'a', sizeof(pay126));
    size_t n = srv_frame(f, 0x81, pay126, 126);                         /* the shortest form of 126 is still accepted */
    pl_ws_rx_init(rx);
    feed_all(rx, f, n, n, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_TEXT && rx->msg_len == 126);

    /* CLOSE payloads (RFC 6455 5.5.1 / 7.4) */
    struct { const char *p; size_t n; bool ok; } cl[] = {
        { "", 0, true }, { "\x03", 1, false }, { "\x03\xe8", 2, true }, { "\x03\xe8" "bye", 5, true },
        { "\x03\xe8\xff\xfe", 4, false },             /* reason is not UTF-8 */
        { "\x03\xed", 2, false },                     /* 1005: must never be on the wire */
        { "\x03\xee", 2, false },                     /* 1006 */
        { "\x03\xf7", 2, false },                     /* 1015 */
        { "\x03\xe7", 2, false },                     /* 999 */
        { "\x03\xec", 2, false },                     /* 1004 */
        { "\x0b\xb7", 2, false },                     /* 2999 */
        { "\x0b\xb8", 2, true },                      /* 3000 */
        { "\x13\x88", 2, true },                      /* 5000 is out, 4999 is in: 0x1387 */
    };
    cl[12].p = "\x13\x87";
    for (size_t i = 0; i < sizeof(cl) / sizeof(cl[0]); i++) {
        n = srv_frame(f, 0x88, cl[i].p, cl[i].n);
        pl_ws_rx_init(rx);
        feed_all(rx, f, n, n, evs, &nev, 8);
        CHECK(nev == 1 && evs[0] == (cl[i].ok ? PL_WS_EV_CLOSE : PL_WS_EV_PROTO_ERR));
    }
    n = srv_frame(f, 0x88, "\x13\x88", 2);                               /* 5000 */
    pl_ws_rx_init(rx);
    feed_all(rx, f, n, n, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_PROTO_ERR);

    /* a PING inside a fragmented TEXT: payload in ctl_buf, the message being assembled stays in msg */
    uint8_t *g = malloc(512);
    size_t o = srv_frame(g, 0x01, "ab", 2);
    o += srv_frame(g + o, 0x89, "zz", 2);
    pl_ws_rx_init(rx);
    feed_all(rx, g, o, o, evs, &nev, 8);
    CHECK(nev == 1 && evs[0] == PL_WS_EV_PING && rx->ctl_len == 2 && memcmp(rx->ctl_buf, "zz", 2) == 0 && rx->in_msg && memcmp(rx->msg, "ab", 2) == 0);
    free(g);
    free(rx);

    /* handshake: the header including its CRLFCRLF must fit PL_WS_MAX_HDR, whatever the chunking */
    uint8_t key[16] = { 0 };
    char req[256], kb[25], acc[29];
    pl_ws_build_handshake(req, sizeof(req), "h", "/", key, kb);
    pl_ws_accept_for(kb, acc);
    static char hs[PL_WS_MAX_HDR + 200];
    for (int extra = 0; extra < 2; extra++) {         /* extra = 0: header of exactly PL_WS_MAX_HDR bytes, 1: one byte more */
        int base = snprintf(hs, sizeof(hs), "HTTP/1.1 101 x\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Accept: %s\r\nX: ", acc);
        size_t fill = PL_WS_MAX_HDR - (size_t)base - 4 + (size_t)extra;
        memset(hs + base, 'a', fill);
        memcpy(hs + base + fill, "\r\n\r\n", 5);
        size_t hl = (size_t)base + fill + 4;
        CHECK(hl == PL_WS_MAX_HDR + (size_t)extra);
        size_t used = 0;
        strcpy(hs + hl, "FRAME");                      /* data of the frame stream right behind the header */
        pl_ws_hs_t whole = pl_ws_check_handshake(hs, hl + 5, kb, &used);
        pl_ws_hs_t first = pl_ws_check_handshake(hs, PL_WS_MAX_HDR, kb, NULL);
        if (!extra) {
            CHECK(whole == PL_WS_HS_OK && used == hl && first == PL_WS_HS_OK);
        } else {
            CHECK(whole == PL_WS_HS_BAD && first == PL_WS_HS_BAD);      /* the same answer for both chunkings */
        }
    }
    /* Connection token lists (RFC 9110 5.6.1): HTAB separators, several lines */
    static const char *const okc[] = {
        "Connection: keep-alive,\tUpgrade\r\n", "Connection: Upgrade\r\nConnection: keep-alive\r\n", "Connection: keep-alive\r\nConnection: Upgrade\r\n",
        "Connection:\t keep-alive , \tupgrade \t\r\n", "Connection: UPGRADE\r\n",
    };
    static const char *const badc[] = { "Connection: xupgrade\r\n", "Connection: upgrade-x\r\n", "Connection: keep-alive\r\nConnection: close\r\n", "Connection: ,\r\n" };
    for (size_t i = 0; i < sizeof(okc) / sizeof(okc[0]) + sizeof(badc) / sizeof(badc[0]); i++) {
        bool good = i < sizeof(okc) / sizeof(okc[0]);
        const char *cline = good ? okc[i] : badc[i - sizeof(okc) / sizeof(okc[0])];
        snprintf(hs, sizeof(hs), "HTTP/1.1 101 x\r\n%sUpgrade: websocket\r\nSec-WebSocket-Accept: %s\r\n\r\n", cline, acc);
        CHECK(pl_ws_check_handshake(hs, strlen(hs), kb, NULL) == (good ? PL_WS_HS_OK : PL_WS_HS_BAD));
    }

    /* keep-alive scheduling: the pong deadline starts with a real send only */
    pl_ka_t ka;
    pl_ka_init(&ka);
    CHECK(pl_ka_poll(&ka, 1000, 60000, 15000) == PL_KA_SEND);            /* the hello is due at once */
    CHECK(pl_ka_poll(&ka, 1000 + 40000, 60000, 15000) == PL_KA_SEND);    /* rate limited, nothing sent: still due, never a timeout */
    CHECK(!ka.waiting && !ka.sent_once);
    pl_ka_sent(&ka, 50000);
    CHECK(ka.waiting && pl_ka_poll(&ka, 50000 + 15000, 60000, 15000) == PL_KA_IDLE && pl_ka_poll(&ka, 50000 + 15001, 60000, 15000) == PL_KA_TIMEOUT);
    pl_ka_answered(&ka);
    CHECK(pl_ka_poll(&ka, 50000 + 59999, 60000, 15000) == PL_KA_IDLE && pl_ka_poll(&ka, 50000 + 60000, 60000, 15000) == PL_KA_SEND);
    pl_ka_sent(&ka, 4294967000u);                                       /* wrap-around of the millisecond counter */
    pl_ka_answered(&ka);
    CHECK(pl_ka_poll(&ka, 4294967000u + 59999u, 60000, 15000) == PL_KA_IDLE && pl_ka_poll(&ka, 4294967000u + 60000u, 60000, 15000) == PL_KA_SEND);

    /* crypto failure contract: HMAC / X25519 report it, nothing is derived from a failed call */
    uint8_t mac[32], pk[32];
    memset(mac, 0x55, sizeof(mac));
    CHECK(pl_hmac_sha256((const uint8_t *)"k", 1, "m", 1, mac) && pl_soft_hmac_sha256((const uint8_t *)"k", 1, "m", 1, mac));
    pl_fault_hmac = true;
    CHECK(!pl_hmac_sha256((const uint8_t *)"k", 1, "m", 1, mac));
    uint8_t zero[32] = { 0 };
    CHECK(memcmp(mac, zero, 32) == 0);                                   /* a failure never leaves a plausible MAC behind */
    CHECK(!pl_crypto_selftest());                                        /* a broken backend keeps the link off */
    pl_fault_hmac = false;
    CHECK(pl_crypto_selftest());
    uint8_t sk[32];
    memset(sk, 7, sizeof(sk));
    CHECK(pl_x25519_pub(pk, sk) && memcmp(pk, zero, 32) != 0);
    pl_fault_x25519 = true;
    memset(pk, 0x55, sizeof(pk));
    CHECK(!pl_x25519_pub(pk, sk) && memcmp(pk, zero, 32) == 0);
    pl_fault_x25519 = false;

    /* a pairing record that cannot be read (EIO) is never restored: here a directory, whose read fails with EISDIR */
    pl_pairing_t q;
    memset(&q, 0xee, sizeof(q));
    CHECK(pl_tokfile_load("/tmp", &q) == -1 && (uint8_t)((uint8_t *)&q)[0] == 0xee);   /* out untouched */
}

void run_basic_tests(void)
{
    test_sha256();
    test_hmac();
    test_sha1_b64_hex();
    test_utf8();
    test_validators();
    test_volume_knob();
    test_review_hardening();
    test_review_round2();
    test_ws_handshake();
    test_ws_frames();
    test_token();
    test_reasm_overlay();
}
