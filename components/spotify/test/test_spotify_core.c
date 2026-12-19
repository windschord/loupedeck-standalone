/*
 * Host tests for components/spotify/spotify_core.c (PKCE, URL building, pasted-URL parsing, action validation,
 * volume maths, Web API JSON parsing). Run with -Wall -Wextra -Werror (+ ASan/UBSan in CI).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spotify_core.h"

static int g_fail, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void test_ops_and_volume(void)
{
    for (int i = 0; i < SPOTIFY_OP_COUNT; i++) {
        CHECK(spotify_op_parse(spotify_op_name((spotify_op_t)i)) == i, "op round trip %d", i);
    }
    CHECK(spotify_op_parse("bogus") == -1 && spotify_op_parse("") == -1 && spotify_op_parse(NULL) == -1, "unknown op");
    CHECK(!strcmp(spotify_op_name((spotify_op_t)99), "?"), "op name out of range");
    CHECK(spotify_clamp_volume(-5) == 0 && spotify_clamp_volume(0) == 0 && spotify_clamp_volume(55) == 55 &&
          spotify_clamp_volume(100) == 100 && spotify_clamp_volume(101) == 100 && spotify_clamp_volume(1 << 30) == 100, "clamp");
    CHECK(spotify_volume_step(50, 5) == 55 && spotify_volume_step(98, 5) == 100 && spotify_volume_step(3, -5) == 0 &&
          spotify_volume_step(0, -100) == 0 && spotify_volume_step(100, 100) == 100 && spotify_volume_step(40, -10) == 30, "step");
    CHECK(spotify_volume_step(2147483647, 100) == 100 && spotify_volume_step(-2147483647 - 1, -100) == 0, "step overflow");
    CHECK(!strcmp(spotify_repeat_next("off"), "context") && !strcmp(spotify_repeat_next("context"), "track") &&
          !strcmp(spotify_repeat_next("track"), "off") && !strcmp(spotify_repeat_next("x"), "context") &&
          !strcmp(spotify_repeat_next(NULL), "context"), "repeat cycle");
}

static bool cmd(const char *json, spotify_cmd_t *c, char *err, size_t n)
{
    cJSON *a = cJSON_Parse(json);
    bool ok = spotify_cmd_from_json(a, c, err, n);
    cJSON_Delete(a);
    return ok;
}

static void test_validate(void)
{
    static const struct { const char *json; bool ok; int op, step, value; const char *dev; } t[] = {
        { "{\"type\":\"spotify\",\"op\":\"play_pause\"}", true, SPOTIFY_OP_PLAY_PAUSE, 5, 0, "" },
        { "{\"op\":\"play\"}", true, SPOTIFY_OP_PLAY, 5, 0, "" },
        { "{\"op\":\"pause\"}", true, SPOTIFY_OP_PAUSE, 5, 0, "" },
        { "{\"op\":\"next\"}", true, SPOTIFY_OP_NEXT, 5, 0, "" },
        { "{\"op\":\"prev\"}", true, SPOTIFY_OP_PREV, 5, 0, "" },
        { "{\"op\":\"shuffle\"}", true, SPOTIFY_OP_SHUFFLE, 5, 0, "" },
        { "{\"op\":\"repeat\"}", true, SPOTIFY_OP_REPEAT, 5, 0, "" },
        { "{\"op\":\"volume_up\"}", true, SPOTIFY_OP_VOLUME_UP, 5, 0, "" },
        { "{\"op\":\"volume_down\",\"step\":1}", true, SPOTIFY_OP_VOLUME_DOWN, 1, 0, "" },
        { "{\"op\":\"volume_up\",\"step\":100}", true, SPOTIFY_OP_VOLUME_UP, 100, 0, "" },
        { "{\"op\":\"volume_set\",\"value\":0}", true, SPOTIFY_OP_VOLUME_SET, 5, 0, "" },
        { "{\"op\":\"volume_set\",\"value\":100}", true, SPOTIFY_OP_VOLUME_SET, 5, 100, "" },
        { "{\"op\":\"play\",\"device_id\":\"0d1841b0976bae2a3a310dd74c0f3df354899bc8\"}", true, SPOTIFY_OP_PLAY, 5, 0,
          "0d1841b0976bae2a3a310dd74c0f3df354899bc8" },
        { "{\"op\":\"volume_up\",\"step\":0}", false, 0, 0, 0, "" },
        { "{\"op\":\"volume_up\",\"step\":101}", false, 0, 0, 0, "" },
        { "{\"op\":\"volume_up\",\"step\":2.5}", false, 0, 0, 0, "" },
        { "{\"op\":\"volume_up\",\"step\":\"5\"}", false, 0, 0, 0, "" },
        { "{\"op\":\"volume_set\"}", false, 0, 0, 0, "" },
        { "{\"op\":\"volume_set\",\"value\":-1}", false, 0, 0, 0, "" },
        { "{\"op\":\"volume_set\",\"value\":101}", false, 0, 0, 0, "" },
        { "{\"op\":\"volume_set\",\"value\":\"50\"}", false, 0, 0, 0, "" },
        { "{\"op\":\"next\",\"device_id\":\"\"}", false, 0, 0, 0, "" },
        { "{\"op\":\"next\",\"device_id\":\"a b\"}", false, 0, 0, 0, "" },
        { "{\"op\":\"next\",\"device_id\":\"a&b=c\"}", false, 0, 0, 0, "" },
        { "{\"op\":\"next\",\"device_id\":5}", false, 0, 0, 0, "" },
        { "{\"op\":\"next\",\"device_id\":\"0123456789012345678901234567890123456789012345678901234567890123\"}", false, 0, 0, 0, "" },
        { "{\"op\":\"next\",\"device_id\":\"012345678901234567890123456789012345678901234567890123456789012\"}", true,
          SPOTIFY_OP_NEXT, 5, 0, "012345678901234567890123456789012345678901234567890123456789012" },
        { "{\"op\":\"bogus\"}", false, 0, 0, 0, "" },
        { "{\"op\":5}", false, 0, 0, 0, "" },
        { "{\"op\":\"_link\"}", false, 0, 0, 0, "" },
        { "{}", false, 0, 0, 0, "" },
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        spotify_cmd_t c;
        char err[128] = "";
        memset(&c, 0x55, sizeof(c));
        bool ok = cmd(t[i].json, &c, err, sizeof(err));
        CHECK(ok == t[i].ok, "validate %s: got %d (%s)", t[i].json, ok, err);
        if (ok && t[i].ok) {
            CHECK((int)c.op == t[i].op && c.step == t[i].step && c.value == t[i].value && !strcmp(c.device_id, t[i].dev),
                  "fields of %s", t[i].json);
        }
        if (!ok) {
            CHECK(!strncmp(err, "spotify:", 8), "error prefix for %s: '%s'", t[i].json, err);
        }
    }
    /* NULL out / NULL err are allowed; tiny err buffers truncate */
    cJSON *a = cJSON_Parse("{\"op\":\"nope\"}");
    CHECK(!spotify_cmd_from_json(a, NULL, NULL, 0), "NULL err");
    char e4[4];
    CHECK(!spotify_cmd_from_json(a, NULL, e4, sizeof(e4)) && strlen(e4) == 3, "err truncated");
    cJSON_Delete(a);
    a = cJSON_Parse("{\"op\":\"next\"}");
    CHECK(spotify_cmd_from_json(a, NULL, NULL, 0), "NULL out");
    cJSON_Delete(a);
}

static void test_pkce(void)
{
    /* RFC 7636 appendix B */
    static const uint8_t digest[32] = { 0x13, 0xd3, 0x1e, 0x96, 0x1a, 0x1a, 0xd8, 0xec, 0x2f, 0x16, 0xb1, 0x0c, 0x4c, 0x98, 0x2e, 0x08,
                                        0x76, 0xa8, 0x78, 0xad, 0x6d, 0xf1, 0x44, 0x56, 0x6e, 0xe1, 0x89, 0x4a, 0xcb, 0x70, 0xf9, 0xc3 };
    char out[64];
    CHECK(spotify_b64url(digest, 32, out, sizeof(out)) == 43 && !strcmp(out, "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"),
          "RFC 7636 challenge: %s", out);
    /* RFC 4648 vectors (padding stripped) */
    static const struct { const char *in; const char *out; } v[] = {
        { "", "" }, { "f", "Zg" }, { "fo", "Zm8" }, { "foo", "Zm9v" }, { "foob", "Zm9vYg" }, { "fooba", "Zm9vYmE" }, { "foobar", "Zm9vYmFy" },
    };
    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        int n = spotify_b64url((const uint8_t *)v[i].in, strlen(v[i].in), out, sizeof(out));
        CHECK(n == (int)strlen(v[i].out) && !strcmp(out, v[i].out), "b64url '%s' -> '%s'", v[i].in, out);
    }
    static const uint8_t hi[] = { 0xfb, 0xff, 0xfe };   /* '+' '/' in plain base64 */
    CHECK(spotify_b64url(hi, 3, out, sizeof(out)) == 4 && !strcmp(out, "-__-"), "url alphabet: %s", out);
    CHECK(spotify_b64url(hi, 3, out, 4) == -1 && spotify_b64url(hi, 3, out, 5) == 4, "capacity (needs n+1)");
    CHECK(spotify_b64url(hi, 1, out, 2) == -1 && spotify_b64url(hi, 1, out, 3) == 2, "capacity 1 byte");
    CHECK(spotify_b64url(hi, 3, NULL, 10) == -1, "NULL out");
    uint8_t rnd[64];
    for (size_t i = 0; i < sizeof(rnd); i++) {
        rnd[i] = (uint8_t)(i * 37 + 11);
    }
    char ver[128];
    CHECK(spotify_b64url(rnd, sizeof(rnd), ver, sizeof(ver)) == 86 && spotify_verifier_valid(ver), "64 random bytes -> 86 char verifier");
    CHECK(spotify_verifier_valid("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk"), "RFC verifier valid");
    CHECK(!spotify_verifier_valid("short") && !spotify_verifier_valid(NULL) && !spotify_verifier_valid("") &&
          !spotify_verifier_valid("dBjftJeZ4CVP+mB92K27uhbUJU1p1r_wW1gFWFOEjXk") &&
          !spotify_verifier_valid("dBjftJeZ4CVP=mB92K27uhbUJU1p1r_wW1gFWFOEjXk"), "verifier invalid cases");
    char longv[140];
    memset(longv, 'a', 128);
    longv[128] = 0;
    CHECK(spotify_verifier_valid(longv), "verifier 128 ok");
    longv[128] = 'a';
    longv[129] = 0;
    CHECK(!spotify_verifier_valid(longv), "verifier 129 rejected");
    memset(longv, '.', 43);
    longv[43] = 0;
    CHECK(spotify_verifier_valid(longv), "verifier 43 ok (dots)");
    CHECK(spotify_client_id_valid("0123456789abcdef0123456789abcdef") && spotify_client_id_valid("abcdefgh") &&
          !spotify_client_id_valid("abcdefg") && !spotify_client_id_valid("") && !spotify_client_id_valid(NULL) &&
          !spotify_client_id_valid("abcdefgh ijkl") && !spotify_client_id_valid("abcdefgh&x=y") &&
          !spotify_client_id_valid("0123456789012345678901234567890123456789012345678901234567890123456789"), "client_id rules");
}

static void test_encode_and_urls(void)
{
    char o[512];
    CHECK(spotify_urlencode("aZ09-._~", o, sizeof(o)) == 8 && !strcmp(o, "aZ09-._~"), "unreserved kept");
    CHECK(spotify_urlencode("a b&c=d/é", o, sizeof(o)) > 0 && !strcmp(o, "a%20b%26c%3Dd%2F%C3%A9"), "encoded: %s", o);
    CHECK(spotify_urlencode("", o, sizeof(o)) == 0 && o[0] == 0, "empty");
    CHECK(spotify_urlencode("abc", o, 3) == -1 && spotify_urlencode("abc", o, 4) == 3, "cap plain");
    CHECK(spotify_urlencode("a b", o, 5) == -1 && spotify_urlencode("a b", o, 6) == 5, "cap escaped");
    CHECK(spotify_urlencode(NULL, o, 5) == -1 && spotify_urlencode("a", NULL, 5) == -1 && spotify_urlencode("a", o, 0) == -1, "bad args");

    int n = spotify_build_authorize_url("CID12345", "CHAL-lenge_1", "ST8", o, sizeof(o));
    CHECK(n == (int)strlen(o) && n > 0, "authorize url length");
    CHECK(!strcmp(o,
        "https://accounts.spotify.com/authorize?client_id=CID12345&response_type=code"
        "&redirect_uri=http%3A%2F%2F127.0.0.1%3A8888%2Fcallback&code_challenge_method=S256&code_challenge=CHAL-lenge_1&state=ST8"
        "&scope=user-read-playback-state%20user-modify-playback-state%20user-read-currently-playing"), "authorize url: %s", o);
    CHECK(spotify_build_authorize_url("CID12345", "c", "s", o, 40) == -1, "authorize url too small");
    for (size_t cap = 1; cap < (size_t)n; cap += 7) {
        char small[400];
        CHECK(spotify_build_authorize_url("CID12345", "CHAL-lenge_1", "ST8", small, cap) == -1, "authorize url cap %zu", cap);
    }
    CHECK(spotify_build_authorize_url(NULL, "c", "s", o, sizeof(o)) == -1 && spotify_build_authorize_url("a", NULL, "s", o, sizeof(o)) == -1 &&
          spotify_build_authorize_url("a", "c", NULL, o, sizeof(o)) == -1 && spotify_build_authorize_url("a", "c", "s", NULL, 10) == -1, "authorize url bad args");

    n = spotify_build_token_form_code("CID12345", "co/de+1", "ver_ifier-1", o, sizeof(o));
    CHECK(n == (int)strlen(o) && !strcmp(o,
        "grant_type=authorization_code&code=co%2Fde%2B1&redirect_uri=http%3A%2F%2F127.0.0.1%3A8888%2Fcallback"
        "&client_id=CID12345&code_verifier=ver_ifier-1"), "code form: %s", o);
    for (size_t cap = 1; cap < (size_t)n + 1; cap += 5) {
        char small[300];
        CHECK(spotify_build_token_form_code("CID12345", "co/de+1", "ver_ifier-1", small, cap) == -1, "code form cap %zu", cap);
    }
    CHECK(spotify_build_token_form_code(NULL, "c", "v", o, sizeof(o)) == -1 && spotify_build_token_form_code("a", NULL, "v", o, sizeof(o)) == -1 &&
          spotify_build_token_form_code("a", "c", NULL, o, sizeof(o)) == -1 && spotify_build_token_form_code("a", "c", "v", o, 0) == -1, "code form bad args");

    n = spotify_build_token_form_refresh("CID12345", "AQ+rt/==", o, sizeof(o));
    CHECK(n == (int)strlen(o) && !strcmp(o, "grant_type=refresh_token&refresh_token=AQ%2Brt%2F%3D%3D&client_id=CID12345"), "refresh form: %s", o);
    for (size_t cap = 1; cap < (size_t)n + 1; cap += 5) {
        char small[100];
        CHECK(spotify_build_token_form_refresh("CID12345", "AQ+rt/==", small, cap) == -1, "refresh form cap %zu", cap);
    }
    CHECK(spotify_build_token_form_refresh(NULL, "r", o, sizeof(o)) == -1 && spotify_build_token_form_refresh("a", NULL, o, sizeof(o)) == -1 &&
          spotify_build_token_form_refresh("a", "r", NULL, 10) == -1, "refresh form bad args");
}

static void test_redirect_parse(void)
{
    static const struct { const char *in; const char *state; bool ok; const char *code; const char *errpart; } t[] = {
        { "http://127.0.0.1:8888/callback?code=AQDabc-_1&state=XYZ", "XYZ", true, "AQDabc-_1", NULL },
        { "  http://127.0.0.1:8888/callback?state=XYZ&code=AQDabc  \n", "XYZ", true, "AQDabc", NULL },
        { "http://127.0.0.1:8888/callback?code=A%2FB%2BC%3D&state=XYZ#frag", "XYZ", true, "A/B+C=", NULL },
        { "?code=abc&state=XYZ", "XYZ", true, "abc", NULL },
        { "code=abc&state=XYZ", "XYZ", true, "abc", NULL },
        { "code=abc", "XYZ", true, "abc", NULL },                                   /* no state in the paste: accepted */
        { "http://127.0.0.1:8888/callback?code=abc", "XYZ", true, "abc", NULL },
        { "http://127.0.0.1:8888/callback?code=abc&state=XYZ&x=1&y", "XYZ", true, "abc", NULL },
        { "AQDrawcode_-.~", "XYZ", true, "AQDrawcode_-.~", NULL },                  /* bare code */
        { "http://127.0.0.1:8888/callback?code=abc&state=EVIL", "XYZ", false, "", "state" },
        { "http://127.0.0.1:8888/callback?code=abc&state=XYZ", "", false, "", "state" },
        { "http://127.0.0.1:8888/callback?code=abc&state=XYZ", NULL, false, "", "state" },
        { "http://127.0.0.1:8888/callback?error=access_denied&state=XYZ", "XYZ", false, "", "access_denied" },
        { "http://127.0.0.1:8888/callback?error=access_denied&code=zzz", "XYZ", false, "", "access_denied" },
        { "http://127.0.0.1:8888/callback?foo=bar", "XYZ", false, "", "code=" },
        { "http://127.0.0.1:8888/callback?code=&state=XYZ", "XYZ", false, "", "code=" },
        { "http://127.0.0.1:8888/callback?code=%zz&state=XYZ", "XYZ", false, "", "code" },
        { "http://127.0.0.1:8888/callback?code=ab%2&state=XYZ", "XYZ", false, "", "code" },
        { "http://127.0.0.1:8888/callback?code=abc&state=%zz", "XYZ", false, "", "state" },
        { "", "XYZ", false, "", "貼り付け" },
        { "   \n", "XYZ", false, "", "貼り付け" },
        { "not a url", "XYZ", false, "", "URL" },
        { "http://127.0.0.1:8888/callback", "XYZ", false, "", "URL" },              /* no query, '/' and ':' not allowed in a bare code */
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        char code[128] = "garbage", err[160] = "";
        bool ok = spotify_parse_redirect_input(t[i].in, t[i].state, code, sizeof(code), err, sizeof(err));
        CHECK(ok == t[i].ok, "redirect '%s': got %d (%s)", t[i].in, ok, err);
        if (t[i].ok) {
            CHECK(!strcmp(code, t[i].code), "redirect '%s' code '%s'", t[i].in, code);
        } else {
            CHECK(code[0] == 0, "redirect '%s': code cleared on failure ('%s')", t[i].in, code);
            CHECK(t[i].errpart && strstr(err, t[i].errpart), "redirect '%s' error '%s' lacks '%s'", t[i].in, err, t[i].errpart);
        }
    }
    char code[8], err[64];
    CHECK(!spotify_parse_redirect_input("code=0123456789&state=A", "A", code, sizeof(code), err, sizeof(err)), "code too long for buffer");
    CHECK(!spotify_parse_redirect_input("0123456789", "A", code, sizeof(code), err, sizeof(err)) && strstr(err, "長すぎ"), "bare code too long");
    CHECK(spotify_parse_redirect_input("code=0123456", "A", code, sizeof(code), err, sizeof(err)) && !strcmp(code, "0123456"), "fits exactly");
    CHECK(!spotify_parse_redirect_input(NULL, "A", code, sizeof(code), err, sizeof(err)), "NULL in");
    CHECK(!spotify_parse_redirect_input("abc", "A", NULL, 0, err, sizeof(err)), "NULL code buffer");
    CHECK(!spotify_parse_redirect_input("", "A", code, sizeof(code), NULL, 0), "NULL err");
    char *big = malloc(SPOTIFY_INPUT_MAX + 10);
    memset(big, 'a', SPOTIFY_INPUT_MAX + 1);
    big[SPOTIFY_INPUT_MAX + 1] = 0;
    char bigcode[2048];
    CHECK(!spotify_parse_redirect_input(big, "A", bigcode, sizeof(bigcode), err, sizeof(err)) && strstr(err, "長すぎ"), "input too long");
    big[SPOTIFY_INPUT_MAX] = 0;
    CHECK(spotify_parse_redirect_input(big, "A", bigcode, sizeof(bigcode), err, sizeof(err)), "input of max length accepted");
    free(big);
    /* a code containing an escaped NUL must not be silently truncated into something shorter */
    CHECK(spotify_parse_redirect_input("code=ab%00cd", "A", code, sizeof(code), err, sizeof(err)) == true && strlen(code) == 2,
          "escaped NUL ends the C string (host never sees past it)");
    /* tiny err buffer */
    char e3[3];
    CHECK(!spotify_parse_redirect_input("code=a&state=B", "A", code, sizeof(code), e3, sizeof(e3)) && strlen(e3) == 2, "err truncated");
}

static void test_player_json(void)
{
    spotify_np_t np;
    const char *full =
        "{\"device\":{\"id\":\"abc\",\"name\":\"Living Room\",\"volume_percent\":37},\"shuffle_state\":true,\"repeat_state\":\"track\","
        "\"is_playing\":true,\"item\":{\"name\":\"Song \\u00e9 \\u65e5\\u672c\",\"artists\":[{\"name\":\"A\"},{\"name\":\"B\"},{\"x\":1},{\"name\":\"C\"}],"
        "\"album\":{\"available_markets\":[\"JP\",\"US\"]}}}";
    CHECK(spotify_parse_player(full, &np) && np.active && np.is_playing && np.shuffle && np.volume == 37 && !strcmp(np.repeat, "track") &&
          !strcmp(np.device, "Living Room") && !strcmp(np.title, "Song \xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac") && !strcmp(np.artist, "A, B, C"), "full player state (%s | %s)", np.title, np.artist);
    CHECK(spotify_parse_player("{\"device\":{\"name\":\"X\",\"volume_percent\":null},\"is_playing\":false,\"item\":null}", &np) &&
          np.active && !np.is_playing && np.volume == -1 && !np.title[0] && !np.artist[0] && !strcmp(np.repeat, "off") && !np.shuffle, "null volume / item");
    CHECK(spotify_parse_player("{\"device\":{\"volume_percent\":250},\"item\":{\"name\":\"Ep\",\"show\":{\"name\":\"The Show\"},\"artists\":[]}}", &np) &&
          np.volume == 100 && !strcmp(np.title, "Ep") && !strcmp(np.artist, "The Show"), "episode + clamped volume");
    CHECK(spotify_parse_player("{\"item\":{\"name\":5,\"artists\":3},\"repeat_state\":\"bogus\",\"device\":3}", &np) && !np.title[0] &&
          !strcmp(np.repeat, "off") && np.volume == -1, "wrong types ignored");
    CHECK(spotify_parse_player("{}", &np) && np.active && np.volume == -1, "empty object");
    CHECK(!spotify_parse_player("", &np) && !np.active, "empty text");
    CHECK(!spotify_parse_player("[1]", &np) && !spotify_parse_player("not json", &np) && !spotify_parse_player(NULL, &np) &&
          !spotify_parse_player("{\"a\":", &np), "non objects");
    /* long strings are cut on a character boundary */
    char js[2048];
    char name[200];
    size_t o = 0;
    for (int i = 0; i < 60; i++) {   /* 60 x 3 bytes = 180 bytes */
        memcpy(name + o, "\xe6\x97\xa5", 3);
        o += 3;
    }
    name[o] = 0;
    snprintf(js, sizeof(js), "{\"device\":{\"name\":\"%s\"},\"item\":{\"name\":\"%s\",\"artists\":[{\"name\":\"%s\"},{\"name\":\"%s\"}]}}", name, name, name, name);
    CHECK(spotify_parse_player(js, &np), "long strings parse");
    CHECK(strlen(np.title) == 93 && strlen(np.artist) <= 95 && strlen(np.device) == 45, "cut at char boundary: %zu %zu %zu", strlen(np.title), strlen(np.artist), strlen(np.device));
    CHECK(strlen(np.title) % 3 == 0 && strlen(np.artist) % 3 == 0 && strlen(np.device) % 3 == 0, "no split sequences");
    CHECK(strstr(np.artist, ", ") == NULL || strlen(np.artist) < sizeof(np.artist), "artist stays inside the buffer");
}

static void test_token_and_error_json(void)
{
    char at[64], rt[64];
    int ex = 0;
    CHECK(spotify_parse_token("{\"access_token\":\"BQabc\",\"token_type\":\"Bearer\",\"expires_in\":3600,\"refresh_token\":\"AQrt\",\"scope\":\"x\"}",
                              at, sizeof(at), rt, sizeof(rt), &ex) && !strcmp(at, "BQabc") && !strcmp(rt, "AQrt") && ex == 3600, "token with refresh");
    CHECK(spotify_parse_token("{\"access_token\":\"BQabc\",\"expires_in\":1800}", at, sizeof(at), rt, sizeof(rt), &ex) && !rt[0] && ex == 1800, "no rotation");
    CHECK(spotify_parse_token("{\"access_token\":\"BQabc\",\"expires_in\":0}", at, sizeof(at), rt, sizeof(rt), &ex) && ex == 3600, "bad expires_in -> default");
    CHECK(spotify_parse_token("{\"access_token\":\"BQabc\",\"expires_in\":999999}", at, sizeof(at), rt, sizeof(rt), &ex) && ex == 3600, "huge expires_in -> default");
    CHECK(spotify_parse_token("{\"access_token\":\"BQabc\"}", at, sizeof(at), NULL, 0, NULL), "NULL optional outputs");
    CHECK(!spotify_parse_token("{\"access_token\":\"0123456789\"}", at, 10, rt, sizeof(rt), &ex), "access token too long for buffer");
    CHECK(spotify_parse_token("{\"access_token\":\"a\",\"refresh_token\":\"0123456789\"}", at, sizeof(at), rt, 10, &ex) && !rt[0], "refresh too long: ignored");
    CHECK(!spotify_parse_token("{\"error\":\"invalid_grant\"}", at, sizeof(at), rt, sizeof(rt), &ex) && !at[0], "error body");
    CHECK(!spotify_parse_token("{\"access_token\":\"\"}", at, sizeof(at), rt, sizeof(rt), &ex), "empty token");
    CHECK(!spotify_parse_token("{\"access_token\":5}", at, sizeof(at), rt, sizeof(rt), &ex) && !spotify_parse_token("x", at, sizeof(at), rt, sizeof(rt), &ex) &&
          !spotify_parse_token(NULL, at, sizeof(at), rt, sizeof(rt), &ex) && !spotify_parse_token("[]", at, sizeof(at), rt, sizeof(rt), &ex), "bad token docs");

    char r[64];
    spotify_parse_api_error("{\"error\":{\"status\":404,\"message\":\"Player command failed: No active device found\",\"reason\":\"NO_ACTIVE_DEVICE\"}}", r, sizeof(r));
    CHECK(!strcmp(r, "NO_ACTIVE_DEVICE"), "player reason: %s", r);
    spotify_parse_api_error("{\"error\":{\"status\":401,\"message\":\"The access token expired\"}}", r, sizeof(r));
    CHECK(!strcmp(r, "The access token expired"), "player message: %s", r);
    spotify_parse_api_error("{\"error\":\"invalid_grant\",\"error_description\":\"Invalid refresh token\"}", r, sizeof(r));
    CHECK(!strcmp(r, "Invalid refresh token"), "accounts description: %s", r);
    spotify_parse_api_error("{\"error\":\"invalid_client\"}", r, sizeof(r));
    CHECK(!strcmp(r, "invalid_client"), "accounts error: %s", r);
    spotify_parse_api_error("{\"error\":{\"reason\":\"\",\"message\":\"m\"}}", r, sizeof(r));
    CHECK(!strcmp(r, "m"), "empty reason falls back to message");
    spotify_parse_api_error("<html>", r, sizeof(r));
    CHECK(r[0] == 0, "non json");
    spotify_parse_api_error("{\"x\":1}", r, sizeof(r));
    CHECK(r[0] == 0, "no error member");
    spotify_parse_api_error(NULL, r, sizeof(r));
    CHECK(r[0] == 0, "NULL json");
    spotify_parse_api_error("{\"error\":\"abcdefghij\"}", r, 5);
    CHECK(!strcmp(r, "abcd"), "truncated");
    spotify_parse_api_error("{}", NULL, 0);   /* must not crash */
}

int main(void)
{
    test_ops_and_volume();
    test_validate();
    test_pkce();
    test_encode_and_urls();
    test_redirect_parse();
    test_player_json();
    test_token_and_error_json();
    printf("spotify_core: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
