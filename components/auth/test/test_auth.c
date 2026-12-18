/*
 * Host tests for the auth component: auth_core.c, auth_store.c, auth_reset.c (REQ-0113, REQ-0636..0642).
 * The crypto backend is test/auth_crypto_host.c, itself checked against RFC vectors first.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "auth_core.h"
#include "auth_store.h"
#include "auth_reset.h"

static int g_fail, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define IT 1000u   /* fast iteration count for tests */
#define PW "correct-horse-battery"
#define SEC 1000ull

static void hexs(const uint8_t *b, size_t n, char *out) { auth_hex_encode(b, n, out, 2 * n + 1); }

/* ------------------------------------------------------------------ crypto vectors */
static void test_crypto(void)
{
    char hx[200];
    uint8_t d[64];
    auth_sha256((const uint8_t *)"abc", 3, d);
    hexs(d, 32, hx);
    CHECK(!strcmp(hx, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "sha256 abc %s", hx);
    auth_sha256((const uint8_t *)"", 0, d);
    hexs(d, 32, hx);
    CHECK(!strcmp(hx, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"), "sha256 empty");
    const char *m2 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";   /* 56 bytes: padding spills into a 2nd block */
    auth_sha256((const uint8_t *)m2, strlen(m2), d);
    hexs(d, 32, hx);
    CHECK(!strcmp(hx, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"), "sha256 2-block");
    /* PBKDF2-HMAC-SHA256 vectors (RFC 7914 section 11, and the usual c=2 / 4096 set) */
    CHECK(auth_pbkdf2_sha256((const uint8_t *)"passwd", 6, (const uint8_t *)"salt", 4, 1, d, 64) == 0, "pbkdf2");
    hexs(d, 64, hx);
    CHECK(!strcmp(hx, "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783"), "pbkdf2 c=1 64B");
    auth_pbkdf2_sha256((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 1, d, 32);
    hexs(d, 32, hx);
    CHECK(!strcmp(hx, "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b"), "pbkdf2 c=1");
    auth_pbkdf2_sha256((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 2, d, 32);
    hexs(d, 32, hx);
    CHECK(!strcmp(hx, "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43"), "pbkdf2 c=2");
    auth_pbkdf2_sha256((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 4096, d, 32);
    hexs(d, 32, hx);
    CHECK(!strcmp(hx, "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a"), "pbkdf2 c=4096");
    auth_pbkdf2_sha256((const uint8_t *)"correct-horse-battery", 21, (const uint8_t *)"0123456789abcdef", 16, AUTH_PBKDF2_ITERATIONS, d, 32);
    hexs(d, 32, hx);   /* value from Python hashlib.pbkdf2_hmac at the production iteration count */
    CHECK(!strcmp(hx, "11e4512ffd1e26335c86e609b67355db6de0d5ebc73ffd6e58422fb2505d2a75"), "pbkdf2 c=100000 %s", hx);
    CHECK(auth_pbkdf2_sha256((const uint8_t *)"p", 1, (const uint8_t *)"s", 1, 0, d, 32) != 0, "zero iterations rejected");
    uint8_t r1[16], r2[16];
    CHECK(auth_random(r1, 16) == 0 && auth_random(r2, 16) == 0 && memcmp(r1, r2, 16) != 0, "random differs");
}

static void test_primitives(void)
{
    uint8_t a[4] = { 1, 2, 3, 4 }, b[4] = { 1, 2, 3, 4 }, o[4];
    CHECK(auth_ct_equal(a, b, 4), "ct equal");
    b[3] = 5;
    CHECK(!auth_ct_equal(a, b, 4), "ct differs in the last byte");
    b[3] = 4; b[0] = 0;
    CHECK(!auth_ct_equal(a, b, 4), "ct differs in the first byte");
    CHECK(auth_ct_equal(a, b, 0), "ct n=0");
    char hx[9];
    CHECK(auth_hex_encode(a, 4, hx, sizeof(hx)) == 8 && !strcmp(hx, "01020304"), "hex encode");
    CHECK(auth_hex_encode(a, 4, hx, 8) == 0, "hex encode: no room for NUL");
    CHECK(auth_hex_decode("0A0b0c0D", 8, o, 4) && o[0] == 10 && o[1] == 11 && o[3] == 13, "hex decode (mixed case)");
    CHECK(!auth_hex_decode("0a0b0c0", 7, o, 4), "hex decode: odd length");
    CHECK(!auth_hex_decode("0a0b0c0g", 8, o, 4), "hex decode: bad digit");
    CHECK(!auth_hex_decode("0a0b0cg0", 8, o, 4), "hex decode: bad digit (high nibble)");
    uint8_t z[4] = { 1, 2, 3, 4 };
    auth_wipe(z, 4);
    CHECK(z[0] == 0 && z[3] == 0, "wipe");
    /* UTF-8 */
    CHECK(auth_utf8_valid("abc", 3) && auth_utf8_valid("", 0), "utf8 ascii");
    CHECK(auth_utf8_valid("\xe3\x81\x82", 3), "utf8 3-byte");
    CHECK(auth_utf8_valid("\xc3\xa9", 2) && auth_utf8_valid("\xf0\x9f\x98\x80", 4), "utf8 2/4-byte");
    CHECK(!auth_utf8_valid("\xe3\x81", 2), "utf8 truncated");
    CHECK(!auth_utf8_valid("\xc3", 1), "utf8 truncated 2-byte at end");
    CHECK(!auth_utf8_valid("\x80", 1) && !auth_utf8_valid("\xc0\x80", 2) && !auth_utf8_valid("\xff", 1), "utf8 stray/overlong/invalid lead");
    CHECK(!auth_utf8_valid("\xe0\x80\x80", 3), "utf8 overlong 3-byte");
    CHECK(!auth_utf8_valid("\xed\xa0\x80", 3), "utf8 surrogate");
    CHECK(!auth_utf8_valid("\xf4\x90\x80\x80", 4), "utf8 > U+10FFFF");
    CHECK(!auth_utf8_valid("\xe3\x41\x82", 3), "utf8 bad continuation");
}

/* ------------------------------------------------------------------ password rules (REQ-0637) */
static void test_password_rules(void)
{
    CHECK(auth_password_check("abcdefghijk", 11) == AUTH_E_PW_SHORT, "11 chars rejected");
    CHECK(auth_password_check("abcdefghijkl", 12) == AUTH_OK, "12 chars accepted");
    char big[AUTH_PW_MAX_LEN + 2];
    memset(big, 'a', sizeof(big));
    CHECK(auth_password_check(big, AUTH_PW_MAX_LEN) == AUTH_OK, "max length accepted");
    CHECK(auth_password_check(big, AUTH_PW_MAX_LEN + 1) == AUTH_E_PW_LONG, "max+1 rejected");
    CHECK(auth_password_check("abcde fghijkl", 13) == AUTH_E_PW_CHARS, "space rejected");
    CHECK(auth_password_check(" abcdefghijkl", 13) == AUTH_E_PW_CHARS, "leading space rejected");
    CHECK(auth_password_check("abcdefghijkl ", 13) == AUTH_E_PW_CHARS, "trailing space rejected");
    CHECK(auth_password_check("abcdefghijk\t", 12) == AUTH_E_PW_CHARS, "tab rejected");
    CHECK(auth_password_check("abcdefghijk\n", 12) == AUTH_E_PW_CHARS, "newline rejected");
    CHECK(auth_password_check("abcdefghijk\x7f", 12) == AUTH_E_PW_CHARS, "DEL rejected");
    CHECK(auth_password_check("abcdefghijk\x01", 12) == AUTH_E_PW_CHARS, "control char rejected");
    CHECK(auth_password_check("abcdefghijk\xc3\xa9", 13) == AUTH_E_PW_CHARS, "non-ASCII rejected");
    CHECK(auth_password_check("\xe3\x83\x91\xe3\x82\xb9\xe3\x83\xaf\xe3\x83\xbc\xe3\x83\x89\xe3\x81\xa7\xe3\x81\x99\xe3\x82\x88\xe3\x81\x82", 30) == AUTH_E_PW_CHARS, "Japanese (even 10 characters) rejected for its characters");
    CHECK(auth_password_check("abcdefghijk\x80", 12) == AUTH_E_PW_CHARS, "0x80 rejected");
    CHECK(auth_password_check("!!!!!!!!!!!!", 12) == AUTH_OK && auth_password_check("~~~~~~~~~~~~", 12) == AUTH_OK, "0x21 and 0x7E accepted");
    /* no complexity rules */
    CHECK(auth_password_check("aaaaaaaaaaaa", 12) == AUTH_OK, "single repeated letter accepted");
    CHECK(auth_password_check("111111111111", 12) == AUTH_OK, "digits only accepted");
    CHECK(auth_password_check("password1234", 12) == AUTH_OK, "common password accepted (no blocklist)");
    CHECK(auth_password_check("ABCDEFGHIJKL", 12) == AUTH_OK, "upper case only accepted");
    CHECK(auth_password_check(NULL, 12) == AUTH_E_ARG, "NULL");
    CHECK(auth_password_check("", 0) == AUTH_E_PW_SHORT, "empty");
}

static void test_password_state(void)
{
    auth_t a;
    auth_init(&a);
    CHECK(a.kind == AUTH_UNSET && !auth_verify_password(&a, PW, strlen(PW)), "unset: nothing verifies");
    CHECK(auth_set_password(&a, "short", 5, IT) == AUTH_E_PW_SHORT && a.kind == AUTH_UNSET, "bad password does not set");
    CHECK(auth_set_password(&a, PW, strlen(PW), 10) == AUTH_E_ARG, "iterations below the minimum");
    CHECK(auth_set_password(&a, PW, strlen(PW), AUTH_PBKDF2_ITER_MAX + 1) == AUTH_E_ARG, "iterations above the maximum");
    char tok[AUTH_TOKEN_STR_LEN + 1];
    CHECK(auth_token_create(&a, "pc", 2, 100, tok, NULL) == AUTH_OK, "token before password");
    CHECK(auth_set_password(&a, PW, strlen(PW), IT) == AUTH_OK && a.kind == AUTH_SET, "set");
    CHECK(auth_verify_password(&a, PW, strlen(PW)), "verify ok");
    CHECK(!auth_verify_password(&a, "correct-horse-batterz", strlen(PW)), "verify wrong (last char)");
    CHECK(!auth_verify_password(&a, "xorrect-horse-battery", strlen(PW)), "verify wrong (first char)");
    CHECK(!auth_verify_password(&a, PW, strlen(PW) - 1), "verify prefix");
    CHECK(!auth_verify_password(&a, "", 0) && !auth_verify_password(&a, NULL, 3), "verify empty/NULL");
    char big[AUTH_PW_MAX_LEN + 8];
    memset(big, 'x', sizeof(big));
    CHECK(!auth_verify_password(&a, big, sizeof(big)), "verify oversized input is refused cheaply");
    CHECK(auth_needs_rehash(&a), "1000 iterations < current constant: re-hash");
    auth_pw_rec_t first = a.pw;
    char sid[AUTH_SESSION_ID_LEN + 1];
    auth_session_create(&a, 0, sid);
    CHECK(auth_set_password(&a, PW, strlen(PW), IT) == AUTH_OK, "set again");
    CHECK(memcmp(first.salt, a.pw.salt, AUTH_SALT_LEN) != 0 && memcmp(first.hash, a.pw.hash, AUTH_HASH_LEN) != 0, "fresh salt -> different hash");
    CHECK(!auth_session_check(&a, sid, strlen(sid), 1), "password change drops every session");
    CHECK(auth_token_count(&a) == 1, "tokens survive a password change");
    a.pw.iterations = AUTH_PBKDF2_ITERATIONS;
    CHECK(!auth_needs_rehash(&a), "current iteration count: no re-hash");
    a.pw.iterations = IT;
    /* physical reset: password + sessions go, tokens stay */
    auth_session_create(&a, 0, sid);
    auth_reset_password(&a);
    CHECK(a.kind == AUTH_UNSET && !auth_verify_password(&a, PW, strlen(PW)), "reset -> unset");
    CHECK(!auth_session_check(&a, sid, strlen(sid), 1), "reset drops sessions");
    CHECK(auth_token_count(&a) == 1, "reset keeps API tokens");
    auth_login_failed(&a, 1, 0);
    auth_reset_password(&a);
    CHECK(auth_login_wait_ms(&a, 1, 0) == 0 && a.bo_global.fails == 0, "reset clears the backoff");
    CHECK(!auth_needs_rehash(&a), "unset needs no rehash");
    /* corrupt state is cleared completely (nothing readable to keep) */
    a.kind = AUTH_CORRUPT;
    auth_reset_password(&a);
    CHECK(a.kind == AUTH_UNSET && auth_token_count(&a) == 0 && a.next_token_id == 1, "reset of a corrupt record starts fresh");
}

/* ------------------------------------------------------------------ record format (REQ-0638) */
static size_t seal(char *buf, size_t n)   /* append a valid sum line to hand-made text */
{
    uint8_t s[32];
    char hx[65];
    auth_sha256((const uint8_t *)buf, n, s);
    hexs(s, 32, hx);
    return n + (size_t)sprintf(buf + n, "sum %s\n", hx);
}

static void test_record(void)
{
    auth_t a, b;
    auth_init(&a);
    char tok[AUTH_TOKEN_STR_LEN + 1], tok2[AUTH_TOKEN_STR_LEN + 1];
    auth_set_password(&a, PW, strlen(PW), IT);
    uint32_t id1, id2;
    auth_token_create(&a, "Docker", 6, 1700000000, tok, &id1);
    auth_token_create(&a, "\xe3\x83\x86\xe3\x82\xb9\xe3\x83\x88", 9, 1700000001, tok2, &id2);   /* UTF-8 name */
    auth_token_check(&a, tok, strlen(tok), 1800000000, NULL);
    char buf[AUTH_FILE_MAX + 1];
    size_t n = auth_serialize(&a, buf, sizeof(buf));
    CHECK(n > 0 && n < 1024, "serialised %zu bytes", n);
    CHECK(strstr(buf, PW) == NULL && strstr(buf, tok) == NULL && strstr(buf, tok + 4) == NULL && strstr(buf, tok2 + 4) == NULL,
          "no plaintext password or token in the record");
    CHECK(strstr(buf, "Docker") == NULL, "names are hex-encoded, so never break the line format");
    CHECK(auth_parse(&b, buf, n) == AUTH_OK, "parse back");
    CHECK(b.kind == AUTH_SET && b.pw.iterations == IT && !memcmp(b.pw.hash, a.pw.hash, 32) && !memcmp(b.pw.salt, a.pw.salt, 16), "password record round trip");
    CHECK(auth_verify_password(&b, PW, strlen(PW)), "restored hash verifies");
    CHECK(auth_token_count(&b) == 2 && b.next_token_id == a.next_token_id, "tokens round trip");
    CHECK(auth_token_check(&b, tok, strlen(tok), 5, NULL) && auth_token_check(&b, tok2, strlen(tok2), 5, NULL), "restored tokens verify");
    CHECK(!strcmp(b.tokens[1].name, "\xe3\x83\x86\xe3\x82\xb9\xe3\x83\x88") && b.tokens[0].created == 1700000000, "name + created restored");
    CHECK(b.tokens[0].last_used == 5, "last_used is RAM only (restored tokens start empty, then updated by use)");
    /* unset record */
    auth_init(&a);
    n = auth_serialize(&a, buf, sizeof(buf));
    CHECK(auth_parse(&b, buf, n) == AUTH_OK && b.kind == AUTH_UNSET, "unset record round trip");
    CHECK(auth_serialize(&a, buf, 10) == 0 && auth_serialize(&a, buf, 1) == 0, "serialize: buffer too small");
    CHECK(auth_serialize(&a, buf, 40) == 0, "serialize: no room for the sum line");

    /* malformed input: never accepted, and the target is left untouched */
    auth_set_password(&b, PW, strlen(PW), IT);
    auth_pw_rec_t keep = b.pw;
    auth_serialize(&b, buf, sizeof(buf));
    char hx64[65], hx32[33];
    memset(hx64, 'a', 64); hx64[64] = 0;
    memset(hx32, 'b', 32); hx32[32] = 0;
    char bad[AUTH_FILE_MAX + 64];
    struct { const char *body; auth_err_t want; const char *what; } cases[] = {
        { "", AUTH_E_FORMAT, "empty" },
        { "LDAUTH 2\nnid 1\n", AUTH_E_FORMAT, "wrong version (and no sum)" },
        { "XDAUTH 1\nnid 1\n", AUTH_E_FORMAT, "bad magic" },
        { "LDAUTH 1\nnid 1\nfoo bar\n", AUTH_E_FORMAT, "unknown record" },
        { "LDAUTH 1\nnid 1\nnid 2\n", AUTH_E_FORMAT, "duplicate nid" },
        { "LDAUTH 1\nnid 0\n", AUTH_E_FORMAT, "nid 0" },
        { "LDAUTH 1\nnid x\n", AUTH_E_FORMAT, "nid not a number" },
        { "LDAUTH 1\nnid 99999999999\n", AUTH_E_FORMAT, "nid overflow" },
        { "LDAUTH 1\nnid -1\n", AUTH_E_FORMAT, "nid negative" },
        { "LDAUTH 1\nnid \n", AUTH_E_FORMAT, "nid empty" },
        { "LDAUTH 1\nnid 1 2\n", AUTH_E_FORMAT, "nid extra field" },
        { "LDAUTH 1\n", AUTH_E_FORMAT, "no nid" },
        { "LDAUTH 1\npw 1000 zz HASH\nnid 1\n", AUTH_E_FORMAT, "pw hex bad" },
        { "LDAUTH 1\nnid 1\npw 1000 SALT HASH\n", AUTH_E_FORMAT, "pw after nid" },
        { "LDAUTH 1\npw 999 SALT HASH\nnid 1\n", AUTH_E_FORMAT, "iterations below minimum" },
        { "LDAUTH 1\npw 99999999 SALT HASH\nnid 1\n", AUTH_E_FORMAT, "iterations above maximum" },
        { "LDAUTH 1\npw 1000 SALT\nnid 1\n", AUTH_E_FORMAT, "pw field count" },
        { "LDAUTH 1\ntok 1 0 41 HASH\nnid 2\n", AUTH_E_FORMAT, "token before nid" },
        { "LDAUTH 1\nnid 5\ntok 1 0 41 zz\n", AUTH_E_FORMAT, "token hash bad" },
        { "LDAUTH 1\nnid 5\ntok 1 0 4 HASH\n", AUTH_E_FORMAT, "token name hex odd" },
        { "LDAUTH 1\nnid 5\ntok 1 0  HASH\n", AUTH_E_FORMAT, "token name empty" },
        { "LDAUTH 1\nnid 5\ntok 1 0 0a HASH\n", AUTH_E_FORMAT, "token name is a control char" },
        { "LDAUTH 1\nnid 5\ntok 1 0 ff HASH\n", AUTH_E_FORMAT, "token name invalid UTF-8" },
        { "LDAUTH 1\nnid 5\ntok 1 x 41 HASH\n", AUTH_E_FORMAT, "token created not a number" },
        { "LDAUTH 1\nnid 5\ntok 0 0 41 HASH\n", AUTH_E_FORMAT, "token id 0" },
        { "LDAUTH 1\nnid 1\ntok 1 0 41 HASH\n", AUTH_E_FORMAT, "token id >= nid" },
        { "LDAUTH 1\nnid 5\ntok 1 0 41\n", AUTH_E_FORMAT, "token field count" },
        { "LDAUTH 1\nnid 5\ntok 1 0 41 a b\n", AUTH_E_FORMAT, "token too many fields" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        /* substitute the placeholders with valid-length hex where the case is about something else */
        char body[512];
        const char *c = cases[i].body;
        size_t o = 0;
        while (*c && o < sizeof(body) - 80) {
            if (!strncmp(c, "SALT", 4)) { memcpy(body + o, hx32, 32); o += 32; c += 4; }
            else if (!strncmp(c, "HASH", 4)) { memcpy(body + o, hx64, 64); o += 64; c += 4; }
            else { body[o++] = *c++; }
        }
        body[o] = 0;
        size_t bl = seal(strcpy(bad, body) ? bad : bad, o);   /* body is copied to bad first */
        auth_t t = b;
        auth_err_t e = auth_parse(&t, bad, bl);
        CHECK(e != AUTH_OK && (cases[i].want == AUTH_E_FORMAT ? e == AUTH_E_FORMAT : e == cases[i].want), "case '%s': got %d", cases[i].what, e);
        CHECK(memcmp(&t, &b, sizeof(t)) == 0, "case '%s': target untouched", cases[i].what);
    }
    /* things the sealed cases above cannot reach */
    n = auth_serialize(&b, buf, sizeof(buf));
    memcpy(bad, buf, n); bad[n - 2] = bad[n - 2] == '0' ? '1' : '0';   /* a digit of the sum */
    CHECK(auth_parse(&b, bad, n) == AUTH_E_CHECKSUM, "corrupt sum -> checksum error");
    memcpy(bad, buf, n); bad[12] ^= 1;      /* flip a bit in the body */
    CHECK(auth_parse(&b, bad, n) != AUTH_OK, "corrupt body rejected");
    CHECK(auth_parse(&b, buf, n - 1) == AUTH_E_FORMAT, "missing final newline");
    CHECK(auth_parse(&b, buf, n - 70) == AUTH_E_FORMAT, "truncated before the sum");
    CHECK(auth_parse(&b, buf, 5) == AUTH_E_FORMAT, "shorter than the magic");
    CHECK(auth_parse(&b, NULL, 5) == AUTH_E_FORMAT, "NULL text");
    memcpy(bad, buf, n);
    memcpy(bad + n, "nid 1\n", 6);
    CHECK(auth_parse(&b, bad, n + 6) == AUTH_E_FORMAT, "data after the sum");
    CHECK(auth_parse(&b, buf, AUTH_FILE_MAX + 1) == AUTH_E_FORMAT, "oversized");
    memcpy(bad, buf, n);
    { char *nid = strstr(bad, "nid "); size_t pre = (size_t)(nid - bad); memmove(bad + pre, bad + pre, 0);
      /* duplicate token id */
      auth_t d; auth_init(&d); char t1[AUTH_TOKEN_STR_LEN + 1];
      auth_token_create(&d, "a", 1, 1, t1, NULL);
      char one[AUTH_FILE_MAX]; size_t on = auth_serialize(&d, one, sizeof(one));
      char *line = strstr(one, "tok "); char *eol = strchr(line, '\n');
      char dup[AUTH_FILE_MAX]; size_t pl = (size_t)(eol - one) + 1; memcpy(dup, one, pl);
      memcpy(dup + pl, line, (size_t)(eol - line) + 1); pl += (size_t)(eol - line) + 1;
      (void)on;
      size_t dl = seal(dup, pl);
      CHECK(auth_parse(&b, dup, dl) == AUTH_E_FORMAT, "duplicate token id"); }
    { /* more tokens than slots */
      char many[AUTH_FILE_MAX]; size_t mn = (size_t)sprintf(many, "LDAUTH 1\nnid 100\n");
      for (int i = 1; i <= AUTH_MAX_TOKENS + 1; i++) mn += (size_t)sprintf(many + mn, "tok %d 0 41 %s\n", i, hx64);
      size_t ml = seal(many, mn);
      CHECK(auth_parse(&b, many, ml) == AUTH_E_FORMAT, "too many tokens"); }
    { /* name longer than the limit */
      char nm[2 * (AUTH_TOKEN_NAME_MAX + 1) + 1]; memset(nm, '4', sizeof(nm) - 1); nm[sizeof(nm) - 1] = 0; /* 33 x 'D' */
      char one[AUTH_FILE_MAX]; size_t mn = (size_t)sprintf(one, "LDAUTH 1\nnid 5\ntok 1 0 %s %s\n", nm, hx64);
      size_t ml = seal(one, mn);
      CHECK(auth_parse(&b, one, ml) == AUTH_E_FORMAT, "token name too long"); }
    CHECK(!memcmp(&b.pw, &keep, sizeof(keep)), "b still intact");
}

/* ------------------------------------------------------------------ sessions (REQ-0640) */
static void test_sessions(void)
{
    auth_t a;
    auth_init(&a);
    char s1[AUTH_SESSION_ID_LEN + 1], s2[AUTH_SESSION_ID_LEN + 1];
    CHECK(auth_session_create(&a, 0, s1) == AUTH_OK && strlen(s1) == 64, "256-bit id = 64 hex chars");
    CHECK(!auth_session_check(&a, s1, 64, 1), "no session while no password is set");
    auth_set_password(&a, PW, strlen(PW), IT);
    auth_session_create(&a, 10 * SEC, s1);
    auth_session_create(&a, 10 * SEC, s2);
    CHECK(strcmp(s1, s2) != 0, "ids are unique");
    CHECK(auth_session_check(&a, s1, 64, 11 * SEC) && auth_session_check(&a, s2, 64, 11 * SEC), "valid");
    CHECK(!strstr((char *)a.sessions, s1), "only a hash of the id is kept");
    CHECK(!auth_session_check(&a, s1, 63, 11 * SEC) && !auth_session_check(&a, s1, 65, 11 * SEC) && !auth_session_check(&a, NULL, 64, 0), "wrong length / NULL");
    char forged[65];
    memcpy(forged, s1, 65); forged[63] = forged[63] == 'a' ? 'b' : 'a';
    CHECK(!auth_session_check(&a, forged, 64, 11 * SEC), "one wrong character");
    /* idle expiry */
    CHECK(auth_session_check(&a, s1, 64, 11 * SEC + AUTH_SESSION_IDLE_MS), "alive right at the idle limit");
    CHECK(!auth_session_check(&a, s2, 64, 11 * SEC + AUTH_SESSION_IDLE_MS + 1 + SEC), "idle expiry");
    /* a request refreshes the idle timer but not the absolute limit */
    uint64_t t = 11 * SEC + AUTH_SESSION_IDLE_MS;
    for (int i = 0; i < 6; i++) { t += AUTH_SESSION_IDLE_MS - SEC; if (!auth_session_check(&a, s1, 64, t)) break; }
    CHECK(!auth_session_check(&a, s1, 64, t + 1), "absolute lifetime (12 h) wins over activity");
    CHECK(!auth_session_check(&a, s1, 64, 5 * SEC), "clock going backwards is not accepted");
    /* logout */
    auth_session_create(&a, 0, s1);
    auth_session_create(&a, 0, s2);
    auth_session_destroy(&a, s1, 64);
    CHECK(!auth_session_check(&a, s1, 64, 1) && auth_session_check(&a, s2, 64, 1), "logout destroys only that session");
    auth_session_destroy(&a, "short", 5);
    auth_session_destroy(&a, NULL, 64);
    CHECK(auth_session_check(&a, s2, 64, 2), "bogus logout ignored");
    CHECK(auth_session_count(&a, 2) == 1, "count");
    auth_sessions_clear(&a);
    CHECK(!auth_session_check(&a, s2, 64, 2) && auth_session_count(&a, 2) == 0, "clear");
    /* a full table evicts the least recently used one */
    char ids[AUTH_MAX_SESSIONS + 1][AUTH_SESSION_ID_LEN + 1];
    for (int i = 0; i <= AUTH_MAX_SESSIONS; i++) auth_session_create(&a, (uint64_t)(100 + i) * SEC, ids[i]);
    CHECK(!auth_session_check(&a, ids[0], 64, 200 * SEC), "oldest evicted");
    int alive = 0;
    for (int i = 1; i <= AUTH_MAX_SESSIONS; i++) alive += auth_session_check(&a, ids[i], 64, 200 * SEC);
    CHECK(alive == AUTH_MAX_SESSIONS, "the others survive");
    /* expired entries are reused before a live one is evicted */
    auth_sessions_clear(&a);
    for (int i = 0; i < AUTH_MAX_SESSIONS; i++) auth_session_create(&a, 0, ids[i]);
    uint64_t late = AUTH_SESSION_IDLE_MS + 5 * SEC;
    auth_session_create(&a, late, ids[AUTH_MAX_SESSIONS]);
    CHECK(auth_session_count(&a, late) == 1, "expired slots are recycled");
}

/* ------------------------------------------------------------------ tokens (REQ-0641) */
static void test_tokens(void)
{
    auth_t a;
    auth_init(&a);
    char tok[AUTH_TOKEN_STR_LEN + 1], t2[AUTH_TOKEN_STR_LEN + 1];
    uint32_t id, id2, got;
    CHECK(auth_token_create(&a, "pc-app", 6, 1700000000, tok, &id) == AUTH_OK, "create");
    CHECK(strlen(tok) == AUTH_TOKEN_STR_LEN && !strncmp(tok, "ldt_", 4), "format ldt_<64 hex>");
    CHECK(a.tokens[0].last_used == 0, "never used yet");
    CHECK(auth_token_check(&a, tok, strlen(tok), 1700000500, &got) && got == id, "valid");
    CHECK(a.tokens[0].last_used == 1700000500, "last_used updated");
    CHECK(a.tokens[0].hash[0] | a.tokens[0].hash[1] | a.tokens[0].hash[2] && strstr((char *)&a.tokens[0], tok) == NULL, "only the hash is stored");
    char wrong[AUTH_TOKEN_STR_LEN + 1];
    memcpy(wrong, tok, sizeof(wrong)); wrong[AUTH_TOKEN_STR_LEN - 1] = wrong[AUTH_TOKEN_STR_LEN - 1] == 'a' ? 'b' : 'a';
    CHECK(!auth_token_check(&a, wrong, strlen(wrong), 1, NULL), "one wrong char");
    CHECK(!auth_token_check(&a, tok + 4, strlen(tok) - 4, 1, NULL), "missing prefix");
    CHECK(!auth_token_check(&a, tok, strlen(tok) - 1, 1, NULL) && !auth_token_check(&a, NULL, 5, 1, NULL), "length / NULL");
    memcpy(wrong, tok, sizeof(wrong)); memcpy(wrong, "ldx_", 4);
    CHECK(!auth_token_check(&a, wrong, strlen(wrong), 1, NULL), "wrong prefix");
    CHECK(a.tokens[0].last_used == 1700000500, "failed checks do not touch last_used");
    CHECK(auth_token_create(&a, "\xe3\x83\x86", 3, 5, t2, &id2) == AUTH_OK && id2 != id && strcmp(tok, t2) != 0, "second token, distinct");
    CHECK(auth_token_check(&a, t2, strlen(t2), 6, &got) && got == id2, "second valid");
    CHECK(auth_token_revoke(&a, id) == AUTH_OK, "revoke");
    CHECK(!auth_token_check(&a, tok, strlen(tok), 7, NULL), "revoked token is refused");
    CHECK(auth_token_check(&a, t2, strlen(t2), 7, NULL), "others unaffected");
    CHECK(auth_token_revoke(&a, id) == AUTH_E_NOTFOUND && auth_token_revoke(&a, 999) == AUTH_E_NOTFOUND, "revoke unknown");
    char t3[AUTH_TOKEN_STR_LEN + 1];
    uint32_t id3;
    auth_token_create(&a, "x", 1, 1, t3, &id3);
    CHECK(id3 > id2, "ids are never reused");
    CHECK(auth_token_name_check("", 0) == AUTH_E_NAME && auth_token_name_check(NULL, 1) == AUTH_E_NAME, "empty name");
    char n33[34]; memset(n33, 'n', 33); n33[33] = 0;
    CHECK(auth_token_name_check(n33, 33) == AUTH_E_NAME && auth_token_name_check(n33, 32) == AUTH_OK, "name length limit 32 bytes");
    CHECK(auth_token_name_check("a\nb", 3) == AUTH_E_NAME && auth_token_name_check("a\x7f", 2) == AUTH_E_NAME, "control chars in name");
    CHECK(auth_token_name_check("\xff\xfe", 2) == AUTH_E_NAME, "invalid UTF-8 in name");
    CHECK(auth_token_name_check("my token (k8s) \xe3\x83\x86", 18) == AUTH_OK, "spaces and Japanese are fine in a name");
    CHECK(auth_token_create(&a, "", 0, 1, t3, NULL) == AUTH_E_NAME, "create with a bad name");
    CHECK(auth_token_count(&a) == 2, "count");
    while (auth_token_count(&a) < AUTH_MAX_TOKENS) auth_token_create(&a, "f", 1, 1, t3, NULL);
    CHECK(auth_token_create(&a, "one-too-many", 12, 1, t3, NULL) == AUTH_E_FULL, "table full");
}

/* ------------------------------------------------------------------ backoff (REQ-0639) */
static void test_backoff(void)
{
    CHECK(auth_backoff_delay_ms(0, 2, 1000, 300000) == 0 && auth_backoff_delay_ms(2, 2, 1000, 300000) == 0, "free attempts");
    CHECK(auth_backoff_delay_ms(3, 2, 1000, 300000) == 1000, "first wait");
    CHECK(auth_backoff_delay_ms(4, 2, 1000, 300000) == 2000 && auth_backoff_delay_ms(5, 2, 1000, 300000) == 4000, "doubles");
    CHECK(auth_backoff_delay_ms(20, 2, 1000, 300000) == 300000, "capped");
    CHECK(auth_backoff_delay_ms(0xFFFFFFFFu, 2, 1000, 300000) == 300000, "huge counts do not overflow");
    auth_t a;
    auth_init(&a);
    uint64_t t = 1000 * SEC;
    uint32_t ip = 0x0a000001, other = 0x0a000002;
    CHECK(auth_login_wait_ms(&a, ip, t) == 0, "fresh");
    CHECK(auth_login_failed(&a, ip, t) == 0 && auth_login_failed(&a, ip, t) == 0, "two free failures");
    CHECK(auth_login_failed(&a, ip, t) == 1000, "third failure -> 1 s");
    CHECK(auth_login_wait_ms(&a, ip, t + 400) == 600, "wait counts down");
    CHECK(auth_login_wait_ms(&a, ip, t + 1000) == 0, "wait over");
    CHECK(auth_login_wait_ms(&a, other, t) == 0, "another IP is not delayed (per-IP)");
    t += 1000;
    CHECK(auth_login_failed(&a, ip, t) == 2000, "next: 2 s");
    t += 2000;
    CHECK(auth_login_failed(&a, ip, t) == 4000, "then 4 s");
    for (int i = 0; i < 30; i++) { t += 400 * SEC; auth_login_failed(&a, ip, t); }
    CHECK(auth_login_wait_ms(&a, ip, t) == AUTH_BO_IP_CAP_MS, "bounded at 5 min");
    auth_login_ok(&a, ip);
    CHECK(auth_login_wait_ms(&a, ip, t) == 0, "success resets");
    /* global limit across many IPs */
    auth_init(&a);
    t = 5000 * SEC;
    for (uint32_t i = 0; i < AUTH_BO_GLOBAL_FREE; i++) auth_login_failed(&a, 100 + i, t);
    CHECK(auth_login_wait_ms(&a, 9999, t) == 0, "below the global threshold");
    auth_login_failed(&a, 200, t);
    CHECK(auth_login_wait_ms(&a, 9999, t) == 1000, "global wait applies to a new IP too");
    for (int i = 0; i < 30; i++) { t += 100 * SEC; auth_login_failed(&a, (uint32_t)(300 + i), t); }
    CHECK(auth_login_wait_ms(&a, 12345, t) == AUTH_BO_GLOBAL_CAP_MS, "global bounded at 1 min");
    /* an anonymous attacker keeps failing: an IP that logged in before is not delayed by the global wait */
    auth_init(&a);
    t = 20000 * SEC;
    const uint32_t owner = 0x0a0000f0, stranger = 0x0a0000f2;
    auth_login_ok(&a, owner);
    CHECK(auth_ip_trusted(&a, owner) && !auth_ip_trusted(&a, stranger), "trusted only after a successful login");
    uint32_t owner_wait_max = 0, stranger_waited = 0;
    int attacker_attempts = 0;
    for (int i = 0; i < 400; i++) {   /* as in the review: one wrong password the moment the global wait ends, from a rotating IP */
        t += (i < 40 ? 200 : AUTH_BO_GLOBAL_CAP_MS + 1);
        uint32_t w = auth_login_wait_ms(&a, owner, t);
        if (w > owner_wait_max) owner_wait_max = w;
        uint32_t atk = (uint32_t)(0x0b000000 + i);
        if (auth_login_wait_ms(&a, atk, t) == 0) { auth_login_failed(&a, atk, t); attacker_attempts++; }
        if (auth_login_wait_ms(&a, stranger, t) > stranger_waited) stranger_waited = auth_login_wait_ms(&a, stranger, t);
    }
    CHECK(attacker_attempts >= 300, "the attacker got a counted attempt in nearly every round (%d)", attacker_attempts);
    CHECK(stranger_waited >= AUTH_BO_GLOBAL_CAP_MS - 1, "an unknown IP is held back by the global backoff the whole time (%u ms)", (unsigned)stranger_waited);
    CHECK(owner_wait_max == 0, "trusted IP is never delayed by the global backoff (max wait %u ms)", (unsigned)owner_wait_max);
    auth_login_failed(&a, owner, t); auth_login_failed(&a, owner, t); auth_login_failed(&a, owner, t);
    CHECK(auth_login_wait_ms(&a, owner, t) == 1000, "trusted IP: per-IP backoff still applies to its own failures");
    CHECK(auth_login_wait_ms(&a, 0x0c000002, t) > 0, "a fresh IP waits on the global backoff");
    /* the trusted table is bounded: the oldest is replaced; a reset forgets it */
    auth_init(&a);
    for (uint32_t i = 0; i < AUTH_TRUSTED_IPS + 1; i++) auth_login_ok(&a, 500 + i);
    CHECK(!auth_ip_trusted(&a, 500) && auth_ip_trusted(&a, 501) && auth_ip_trusted(&a, 500 + AUTH_TRUSTED_IPS), "4 trusted IPs, oldest dropped");
    auth_login_ok(&a, 501);
    CHECK(auth_ip_trusted(&a, 501) && a.trusted_ip[0] != 0, "a repeat login does not consume a slot");
    auth_login_ok(&a, 0);
    CHECK(!auth_ip_trusted(&a, 0), "IP 0 (unknown) is never trusted");
    auth_reset_password(&a);
    CHECK(!auth_ip_trusted(&a, 501), "the physical reset forgets trusted IPs");
    /* old state is forgotten */
    t += AUTH_BO_FORGET_MS + AUTH_BO_IP_CAP_MS;
    auth_login_failed(&a, 1, t);
    CHECK(a.bo_global.fails == 1, "global counter forgotten after an hour of quiet");
    /* more IPs than slots: the least recently seen is replaced */
    auth_init(&a);
    for (uint32_t i = 0; i < AUTH_BO_IPS + 3; i++) auth_login_failed(&a, 1000 + i, 10 * SEC + i * 1000);
    int used = 0;
    for (int i = 0; i < AUTH_BO_IPS; i++) used += a.bo_ip[i].used;
    CHECK(used == AUTH_BO_IPS, "table stays bounded");
    int newest = 0;
    for (int i = 0; i < AUTH_BO_IPS; i++) newest |= a.bo_ip[i].used && a.bo_ip[i].ip == 1000 + AUTH_BO_IPS + 2;
    CHECK(newest, "newest tracked");
}

/* ------------------------------------------------------------------ headers + decision */
static void test_headers(void)
{
    char v[80];
    CHECK(auth_cookie_get("ldsid=abc", "ldsid", v, sizeof(v)) && !strcmp(v, "abc"), "cookie only");
    CHECK(auth_cookie_get("a=1; ldsid=abc; b=2", "ldsid", v, sizeof(v)) && !strcmp(v, "abc"), "cookie in the middle");
    CHECK(auth_cookie_get("a=1;ldsid=abc", "ldsid", v, sizeof(v)) && !strcmp(v, "abc"), "no space after ;");
    CHECK(!auth_cookie_get("xldsid=abc", "ldsid", v, sizeof(v)), "name must match fully (prefix)");
    CHECK(!auth_cookie_get("ldsidx=abc", "ldsid", v, sizeof(v)), "name must match fully (suffix)");
    CHECK(!auth_cookie_get("ldsid", "ldsid", v, sizeof(v)) && !auth_cookie_get("", "ldsid", v, sizeof(v)), "no value / empty");
    CHECK(!auth_cookie_get(NULL, "ldsid", v, sizeof(v)) && !auth_cookie_get("ldsid=1", NULL, v, sizeof(v)) && !auth_cookie_get("ldsid=1", "ldsid", NULL, 5) && !auth_cookie_get("ldsid=1", "ldsid", v, 0), "NULL args");
    CHECK(!auth_cookie_get("ldsid=0123456789", "ldsid", v, 5), "value longer than the buffer is refused, never truncated");
    CHECK(auth_cookie_get("ldsid=", "ldsid", v, sizeof(v)) && v[0] == 0, "empty value");
    const char *t;
    size_t n;
    CHECK(auth_bearer_get("Bearer xyz", &t, &n) && n == 3 && !strncmp(t, "xyz", 3), "bearer");
    CHECK(auth_bearer_get("bEaReR   xyz  ", &t, &n) && n == 3, "case-insensitive scheme, extra spaces");
    CHECK(!auth_bearer_get("Basic xyz", &t, &n) && !auth_bearer_get("Bearer", &t, &n) && !auth_bearer_get("Bear", &t, &n) && !auth_bearer_get(NULL, &t, &n), "not bearer");
    CHECK(auth_bearer_get("Bearer ", &t, &n) && n == 0, "empty token");
    char c[160];
    size_t cl = auth_cookie_set_str(c, sizeof(c), "SID");
    CHECK(cl > 0 && !strcmp(c, "ldsid=SID; HttpOnly; SameSite=Strict; Path=/; Max-Age=43200"), "cookie attributes: %s", c);
    CHECK(auth_cookie_set_str(c, 10, "SID") == 0, "cookie buffer too small");
    cl = auth_cookie_clear_str(c, sizeof(c));
    CHECK(cl > 0 && strstr(c, "Max-Age=0") && strstr(c, "HttpOnly") && strstr(c, "SameSite=Strict"), "clear cookie");
    CHECK(auth_cookie_clear_str(c, 10) == 0, "clear: buffer too small");
}

static void test_decide(void)
{
    auth_t a;
    auth_init(&a);
    auth_who_t w;
    char tok[AUTH_TOKEN_STR_LEN + 1], sid[AUTH_SESSION_ID_LEN + 1], ck[120], ah[120];
    uint64_t now = 100 * SEC;
    auth_token_create(&a, "k8s", 3, 1, tok, NULL);   /* a token exists before any password (as after a physical reset) */
    snprintf(ah, sizeof(ah), "Bearer %s", tok);
#define D(pol, mut, cookie, authz, csrf) auth_decide(&a, pol, mut, cookie, authz, csrf, now, 50, &w)
    /* --- no password yet (REQ-0636) --- */
    CHECK(D(AUTH_POLICY_PUBLIC, false, NULL, NULL, false) == AUTH_ALLOW, "unset: public page allowed");
    CHECK(D(AUTH_POLICY_PROTECTED, true, NULL, NULL, true) == AUTH_DENY_SETUP_REQUIRED, "unset: mutating endpoint refused");
    CHECK(D(AUTH_POLICY_PROTECTED, false, NULL, NULL, true) == AUTH_DENY_SETUP_REQUIRED, "unset: protected GET refused");
    CHECK(D(AUTH_POLICY_SESSION_ONLY, true, NULL, NULL, true) == AUTH_DENY_SETUP_REQUIRED, "unset: session-only refused");
    CHECK(D(AUTH_POLICY_SETUP, true, NULL, NULL, true) == AUTH_ALLOW, "unset: setup endpoint open");
    CHECK(D(AUTH_POLICY_SETUP, true, NULL, NULL, false) == AUTH_DENY_CSRF, "setup endpoint still needs the CSRF header");
    CHECK(D(AUTH_POLICY_PROTECTED, true, NULL, ah, false) == AUTH_ALLOW && w.via == AUTH_VIA_TOKEN, "unset: kept tokens keep working (REQ-0642)");
    CHECK(D(AUTH_POLICY_SESSION_ONLY, true, NULL, ah, true) == AUTH_DENY_SESSION_REQUIRED, "unset: tokens cannot manage tokens/password");
    CHECK(D(AUTH_POLICY_PROTECTED, true, "ldsid=0000000000000000000000000000000000000000000000000000000000000000", NULL, true) == AUTH_DENY_SETUP_REQUIRED, "unset: cookie is worthless");
    /* --- password set --- */
    auth_set_password(&a, PW, strlen(PW), IT);
    auth_session_create(&a, now, sid);
    snprintf(ck, sizeof(ck), "x=1; ldsid=%s", sid);
    CHECK(D(AUTH_POLICY_SETUP, true, NULL, NULL, true) == AUTH_DENY_ALREADY_SET, "set: setup endpoint refused (REQ-0636)");
    CHECK(D(AUTH_POLICY_PROTECTED, false, NULL, NULL, false) == AUTH_DENY_UNAUTH, "anonymous GET refused");
    CHECK(D(AUTH_POLICY_PROTECTED, true, NULL, NULL, true) == AUTH_DENY_UNAUTH, "anonymous mutating refused");
    CHECK(D(AUTH_POLICY_PROTECTED, false, "ldsid=garbage", NULL, false) == AUTH_DENY_UNAUTH, "garbage cookie");
    CHECK(D(AUTH_POLICY_PROTECTED, false, "ldsid=", NULL, false) == AUTH_DENY_UNAUTH, "empty cookie");
    CHECK(D(AUTH_POLICY_PROTECTED, false, "other=1", NULL, false) == AUTH_DENY_UNAUTH, "unrelated cookie");
    CHECK(D(AUTH_POLICY_PROTECTED, false, NULL, "Bearer ldt_nope", false) == AUTH_DENY_UNAUTH, "bad token");
    CHECK(D(AUTH_POLICY_PROTECTED, false, NULL, "Bearer", false) == AUTH_DENY_UNAUTH, "no credentials, scheme alone is not Bearer");
    CHECK(D(AUTH_POLICY_PROTECTED, false, NULL, "Basic dXNlcjpwdw==", false) == AUTH_DENY_UNAUTH, "Basic is not accepted");
    CHECK(D(AUTH_POLICY_PROTECTED, false, ck, NULL, false) == AUTH_ALLOW && w.via == AUTH_VIA_SESSION, "session GET (no CSRF header needed)");
    CHECK(D(AUTH_POLICY_PROTECTED, true, ck, NULL, true) == AUTH_ALLOW, "session mutating with CSRF ok");
    CHECK(D(AUTH_POLICY_PROTECTED, true, ck, NULL, false) == AUTH_DENY_CSRF, "session mutating: Origin check kept (REQ-0640)");
    CHECK(D(AUTH_POLICY_SESSION_ONLY, true, ck, NULL, false) == AUTH_DENY_CSRF, "session-only mutating: Origin check kept");
    CHECK(D(AUTH_POLICY_SESSION_ONLY, true, ck, NULL, true) == AUTH_ALLOW, "session-only with a session");
    CHECK(D(AUTH_POLICY_PROTECTED, true, NULL, ah, false) == AUTH_ALLOW && w.via == AUTH_VIA_TOKEN, "token mutating needs no Origin/CSRF");
    CHECK(D(AUTH_POLICY_PROTECTED, false, NULL, "bearer  ", false) == AUTH_DENY_UNAUTH, "empty bearer");
    CHECK(D(AUTH_POLICY_PROTECTED, true, ck, ah, false) == AUTH_DENY_CSRF, "token + our cookie in one request: CSRF check applies");
    CHECK(D(AUTH_POLICY_PROTECTED, true, ck, ah, true) == AUTH_ALLOW, "token + cookie with CSRF ok");
    CHECK(D(AUTH_POLICY_PROTECTED, true, "other=1", ah, false) == AUTH_ALLOW, "token + unrelated cookie: no CSRF needed");
    CHECK(D(AUTH_POLICY_PROTECTED, true, ck, "Bearer ldt_bad", true) == AUTH_DENY_UNAUTH, "bad token is not rescued by a valid cookie");
    CHECK(D(AUTH_POLICY_SESSION_ONLY, true, NULL, ah, true) == AUTH_DENY_SESSION_REQUIRED, "token on a session-only endpoint");
    CHECK(D(AUTH_POLICY_SESSION_ONLY, true, NULL, NULL, true) == AUTH_DENY_UNAUTH, "anonymous on a session-only endpoint");
    CHECK(D(AUTH_POLICY_PUBLIC_CSRF, true, NULL, NULL, true) == AUTH_ALLOW && D(AUTH_POLICY_PUBLIC_CSRF, true, NULL, NULL, false) == AUTH_DENY_CSRF, "login/logout: CSRF only");
    CHECK(D(AUTH_POLICY_PUBLIC_CSRF, false, NULL, NULL, false) == AUTH_ALLOW, "public_csrf GET");
    CHECK(auth_decide(&a, AUTH_POLICY_PROTECTED, false, ck, NULL, false, now, 50, NULL) == AUTH_ALLOW, "who may be NULL");
    /* expiry / revoke / logout / password change */
    CHECK(auth_decide(&a, AUTH_POLICY_PROTECTED, false, ck, NULL, false, now + AUTH_SESSION_IDLE_MS + 5 * SEC, 50, &w) == AUTH_DENY_UNAUTH, "expired session refused");
    auth_session_create(&a, now, sid);
    snprintf(ck, sizeof(ck), "ldsid=%s", sid);
    CHECK(D(AUTH_POLICY_PROTECTED, false, ck, NULL, false) == AUTH_ALLOW, "new session");
    auth_session_destroy(&a, sid, 64);
    CHECK(D(AUTH_POLICY_PROTECTED, false, ck, NULL, false) == AUTH_DENY_UNAUTH, "after logout");
    auth_session_create(&a, now, sid);
    snprintf(ck, sizeof(ck), "ldsid=%s", sid);
    auth_set_password(&a, PW, strlen(PW), IT);
    CHECK(D(AUTH_POLICY_PROTECTED, false, ck, NULL, false) == AUTH_DENY_UNAUTH, "after a password change");
    auth_token_revoke(&a, a.tokens[0].id);
    CHECK(D(AUTH_POLICY_PROTECTED, false, NULL, ah, false) == AUTH_DENY_UNAUTH, "revoked token refused");
    /* --- corrupt record: fail closed --- */
    a.kind = AUTH_CORRUPT;
    CHECK(D(AUTH_POLICY_PROTECTED, false, NULL, NULL, true) == AUTH_DENY_CORRUPT, "corrupt: protected refused");
    CHECK(D(AUTH_POLICY_SETUP, true, NULL, NULL, true) == AUTH_DENY_CORRUPT, "corrupt: setup refused (no takeover)");
    CHECK(D(AUTH_POLICY_PUBLIC, false, NULL, NULL, false) == AUTH_ALLOW, "corrupt: public page still served");
#undef D
}

/* ------------------------------------------------------------------ store (REQ-0638) */
static void test_store(void)
{
    char dir[] = "/tmp/authtestXXXXXX";
    if (!mkdtemp(dir)) { CHECK(0, "mkdtemp"); return; }
    char path[128], tmp[140];
    snprintf(path, sizeof(path), "%s/auth.dat", dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    auth_t a, b;
    auth_init(&a);
    CHECK(auth_store_load(&b, path) == AUTH_LOAD_MISSING && b.kind == AUTH_UNSET, "missing file -> unset");
    auth_set_password(&a, PW, strlen(PW), IT);
    char tok[AUTH_TOKEN_STR_LEN + 1];
    auth_token_create(&a, "ci", 2, 7, tok, NULL);
    CHECK(auth_store_save(&a, path) == AUTH_OK, "save");
    struct stat st;
    CHECK(stat(tmp, &st) != 0, "no tmp file left behind");
    CHECK(auth_store_load(&b, path) == AUTH_LOAD_OK && b.kind == AUTH_SET && auth_verify_password(&b, PW, strlen(PW)), "load");
    CHECK(auth_token_check(&b, tok, strlen(tok), 1, NULL), "tokens load");
    /* raw file must not contain the secrets */
    char raw[AUTH_FILE_MAX]; FILE *f = fopen(path, "rb"); size_t rn = f ? fread(raw, 1, sizeof(raw) - 1, f) : 0; if (f) fclose(f); raw[rn] = 0;
    CHECK(rn > 0 && !strstr(raw, PW) && !strstr(raw, tok + 4), "file holds no plaintext");
    /* atomic save failure: the previous file survives intact */
    CHECK(mkdir(tmp, 0700) == 0, "mkdir tmp");
    auth_t c = a;
    auth_reset_password(&c);
    CHECK(auth_store_save(&c, path) == AUTH_E_IO, "save fails when the tmp file cannot be created");
    CHECK(auth_store_load(&b, path) == AUTH_LOAD_OK && b.kind == AUTH_SET, "old record intact after a failed save");
    rmdir(tmp);
    char sub[160];
    snprintf(sub, sizeof(sub), "%s/nodir/auth.dat", dir);
    CHECK(auth_store_save(&a, sub) == AUTH_E_IO, "save into a missing directory");
    /* rename failure: the target is a directory */
    char tdir[160];
    snprintf(tdir, sizeof(tdir), "%s/asdir", dir);
    mkdir(tdir, 0700);
    CHECK(auth_store_save(&a, tdir) == AUTH_E_IO, "rename onto a directory fails");
    char tdir_tmp[170]; snprintf(tdir_tmp, sizeof(tdir_tmp), "%s.tmp", tdir);
    CHECK(stat(tdir_tmp, &st) != 0, "tmp removed after a rename failure");
    rmdir(tdir);
    /* a stale tmp (power loss during save) is discarded; the committed file wins */
    f = fopen(tmp, "wb"); fputs("garbage", f); fclose(f);
    CHECK(auth_store_load(&b, path) == AUTH_LOAD_OK && stat(tmp, &st) != 0, "stale tmp ignored and removed");
    /* corrupt files fail closed */
    f = fopen(path, "wb"); fputs("LDAUTH 1\nnid 1\nsum 00\n", f); fclose(f);
    CHECK(auth_store_load(&b, path) == AUTH_LOAD_CORRUPT && b.kind == AUTH_CORRUPT && auth_token_count(&b) == 0, "bad record -> corrupt");
    f = fopen(path, "wb"); fclose(f);
    CHECK(auth_store_load(&b, path) == AUTH_LOAD_CORRUPT, "empty file -> corrupt (not 'unset': nobody can take over)");
    f = fopen(path, "wb"); for (int i = 0; i < 6000; i++) fputc('a', f); fclose(f);
    CHECK(auth_store_load(&b, path) == AUTH_LOAD_CORRUPT, "oversized file -> corrupt");
    auth_reset_password(&b);
    CHECK(b.kind == AUTH_UNSET, "physical reset recovers from a corrupt record");
    auth_store_save(&b, path);
    CHECK(auth_store_load(&b, path) == AUTH_LOAD_OK && b.kind == AUTH_UNSET, "reset state persisted");
    /* unset + tokens survive a reload (physical reset keeps tokens) */
    auth_reset_password(&a);
    auth_store_save(&a, path);
    CHECK(auth_store_load(&b, path) == AUTH_LOAD_OK && b.kind == AUTH_UNSET && auth_token_check(&b, tok, strlen(tok), 1, NULL), "reset keeps tokens on flash");
    auth_store_remove(path);
    CHECK(stat(path, &st) != 0, "remove");
    rmdir(dir);
}


/* ------------------------------------------------------------------ one-time setup code (REQ-0636) */
static void test_selftest(void)
{
    CHECK(auth_crypto_selftest() == AUTH_OK, "PBKDF2 known-answer self-test passes on the host backend");
}

static void test_setup_code(void)
{
    auth_t a;
    auth_init(&a);
    bool rot;
    CHECK(!a.setup_code_valid && !auth_setup_code_check(&a, "000000", 6, &rot) && !rot, "no code until one is generated");
    CHECK(auth_setup_code_ensure(&a) == AUTH_OK && a.setup_code_valid, "ensure generates");
    char first[AUTH_SETUP_CODE_LEN + 1];
    memcpy(first, a.setup_code, sizeof(first));
    int digits = 0;
    for (int i = 0; i < AUTH_SETUP_CODE_LEN; i++) digits += a.setup_code[i] >= '0' && a.setup_code[i] <= '9';
    CHECK(digits == AUTH_SETUP_CODE_LEN && a.setup_code[AUTH_SETUP_CODE_LEN] == 0, "6 digits");
    CHECK(auth_setup_code_ensure(&a) == AUTH_OK && !strcmp(first, a.setup_code), "ensure keeps an existing code");
    /* wrong / missing codes are refused */
    char wrong[8];
    memcpy(wrong, first, 7); wrong[5] = wrong[5] == '0' ? '1' : '0';
    CHECK(!auth_setup_code_check(&a, wrong, 6, &rot) && !rot && a.setup_fails == 1, "wrong code (last digit)");
    memcpy(wrong, first, 7); wrong[0] = wrong[0] == '0' ? '1' : '0';
    CHECK(!auth_setup_code_check(&a, wrong, 6, &rot) && a.setup_fails == 2, "wrong code (first digit)");
    CHECK(!auth_setup_code_check(&a, NULL, 0, &rot) && a.setup_fails == 3, "missing code counts as an attempt");
    CHECK(!auth_setup_code_check(&a, first, 5, &rot) && a.setup_fails == 4, "too short");
    CHECK(!auth_setup_code_check(&a, "1234567", 7, NULL), "too long, NULL rotated pointer allowed");
    /* 5th wrong attempt: the code is replaced and the old (even if right) one stops working */
    CHECK(a.setup_code_valid && a.setup_fails == 0, "attempt limit reached: counter reset with a new code");
    int same = !strcmp(first, a.setup_code);
    int tries = 0;
    while (same && tries++ < 20) {   /* 1-in-a-million collisions: regenerate until it differs */
        memcpy(first, a.setup_code, sizeof(first));
        for (int i = 0; i < AUTH_SETUP_CODE_TRIES; i++) auth_setup_code_check(&a, "x", 1, NULL);
        same = !strcmp(first, a.setup_code);
    }
    CHECK(!same, "a new code after %d wrong attempts", AUTH_SETUP_CODE_TRIES);
    CHECK(!auth_setup_code_check(&a, first, 6, &rot), "the rotated-away code no longer works");
    char cur[AUTH_SETUP_CODE_LEN + 1];
    memcpy(cur, a.setup_code, sizeof(cur));
    rot = true;
    CHECK(auth_setup_code_check(&a, cur, 6, &rot) && !rot, "correct code accepted");
    CHECK(auth_setup_code_check(&a, cur, 6, &rot), "accepted again until the password is set (it is not consumed by a check)");
    /* rotation flag */
    auth_t b;
    auth_init(&b);
    auth_setup_code_ensure(&b);
    for (int i = 0; i < AUTH_SETUP_CODE_TRIES - 1; i++) { auth_setup_code_check(&b, "x", 1, &rot); CHECK(!rot, "no rotation before the limit"); }
    auth_setup_code_check(&b, "x", 1, &rot);
    CHECK(rot, "rotation reported at the limit");
    /* setting the password retires the code; a reset makes a new one; regen only while unset */
    auth_set_password(&a, PW, strlen(PW), IT);
    CHECK(!a.setup_code_valid && a.setup_code[0] == 0, "password set: code wiped");
    CHECK(!auth_setup_code_check(&a, cur, 6, &rot), "code unusable while a password exists");
    CHECK(auth_setup_code_ensure(&a) == AUTH_E_STATE && auth_setup_code_regen(&a) == AUTH_E_STATE && !a.setup_code_valid, "no code in the SET state");
    auth_reset_password(&a);
    CHECK(a.kind == AUTH_UNSET && a.setup_code_valid, "physical reset: a fresh code (owner verification after reset too)");
    a.kind = AUTH_CORRUPT;
    auth_reset_password(&a);
    CHECK(a.kind == AUTH_UNSET && a.setup_code_valid, "reset of a corrupt record also arms a code");
    /* cumulative cap: AUTH_SETUP_CODE_MAX_FAILS wrong codes in total (rotations do not reset it) close setup */
    auth_init(&b);
    auth_setup_code_ensure(&b);
    bool seen_rot = false;
    for (int i = 0; i < AUTH_SETUP_CODE_MAX_FAILS - 1; i++) { auth_setup_code_check(&b, "x", 1, &rot); seen_rot |= rot; }
    CHECK(seen_rot && !auth_setup_is_locked(&b) && b.setup_code_valid && b.setup_fails_total == AUTH_SETUP_CODE_MAX_FAILS - 1, "below the cap: still open (rotated meanwhile)");
    char good[AUTH_SETUP_CODE_LEN + 1];
    memcpy(good, b.setup_code, sizeof(good));
    CHECK(!auth_setup_code_check(&b, "x", 1, &rot) && rot, "the cap-th wrong code");
    CHECK(auth_setup_is_locked(&b) && !b.setup_code_valid && b.setup_code[0] == 0, "setup locked, code wiped");
    CHECK(!auth_setup_code_check(&b, good, 6, &rot) && !rot, "even the right (old) code is refused while locked");
    CHECK(auth_setup_code_ensure(&b) == AUTH_OK && !b.setup_code_valid && auth_setup_is_locked(&b), "ensure() does not reopen it (boot-time logic cannot)");
    CHECK(auth_decide(&b, AUTH_POLICY_SETUP, true, NULL, NULL, true, 0, 0, NULL) == AUTH_ALLOW, "(policy layer is unchanged: the lock is in the code check)");
    CHECK(auth_setup_unlock(&b) == AUTH_OK && !auth_setup_is_locked(&b) && b.setup_code_valid && b.setup_fails_total == 0 && b.setup_fails == 0, "physical button: reopened with a fresh code and a cleared counter");
    CHECK(auth_setup_code_check(&b, b.setup_code, 6, &rot), "the new code works");
    for (int i = 0; i < AUTH_SETUP_CODE_MAX_FAILS; i++) auth_setup_code_check(&b, "x", 1, NULL);
    CHECK(auth_setup_is_locked(&b), "locks again after another cap");
    auth_reset_password(&b);
    CHECK(!auth_setup_is_locked(&b) && b.setup_code_valid && b.setup_fails_total == 0, "reset also clears the lock");
    auth_set_password(&b, PW, strlen(PW), IT);
    CHECK(auth_setup_unlock(&b) == AUTH_E_STATE && !auth_setup_is_locked(&b), "no unlock in the SET state");
    /* the code is RAM only */
    char buf[AUTH_FILE_MAX + 1];
    size_t n = auth_serialize(&a, buf, sizeof(buf));
    CHECK(n > 0 && strstr(buf, a.setup_code) == NULL, "never written to the record");
    auth_t c;
    CHECK(auth_parse(&c, buf, n) == AUTH_OK && !c.setup_code_valid, "a reloaded record has no code until ensure() runs");
}

/* ------------------------------------------------------------------ NVS-like backend: save/load round trip, failure modes.
 * That "POST /api/storage/format" does not touch the credentials is NOT tested here (it is a property of the firmware's
 * storage code): see scripts/check_auth_storage.sh (CI) and the device procedure in docs/TESTING.md. */
typedef struct { char data[AUTH_FILE_MAX + 2]; size_t n; bool have; bool fail_write; int writes; } mem_t;
static int mem_rd(void *c, char *buf, size_t cap, size_t *n) { mem_t *m = c; if (!m->have) return 1; if (m->n + 1 > cap) return -1; memcpy(buf, m->data, m->n); *n = m->n; return 0; }
static int mem_wr(void *c, const char *buf, size_t n) { mem_t *m = c; if (m->fail_write) return -1; memcpy(m->data, buf, n); m->n = n; m->have = true; m->writes++; return 0; }
static void mem_er(void *c) { mem_t *m = c; m->have = false; }

static void test_backend_roundtrip(void)
{
    mem_t nvs;
    memset(&nvs, 0, sizeof(nvs));
    auth_backend_t be = { mem_rd, mem_wr, mem_er, &nvs };
    auth_t a, b;
    CHECK(auth_store_load_b(&a, &be) == AUTH_LOAD_MISSING && a.kind == AUTH_UNSET, "empty NVS: unset");
    auth_set_password(&a, PW, strlen(PW), IT);
    char tok[AUTH_TOKEN_STR_LEN + 1];
    auth_token_create(&a, "ci", 2, 1, tok, NULL);
    CHECK(auth_store_save_b(&a, &be) == AUTH_OK && nvs.writes == 1, "save");
    CHECK(auth_store_load_b(&b, &be) == AUTH_LOAD_OK && b.kind == AUTH_SET, "reload: the password is set");
    CHECK(auth_verify_password(&b, PW, strlen(PW)) && auth_token_check(&b, tok, strlen(tok), 1, NULL), "password and tokens survive a save/load round trip");
    CHECK(auth_decide(&b, AUTH_POLICY_SETUP, true, NULL, NULL, true, 0, 0, NULL) == AUTH_DENY_ALREADY_SET, "unauthenticated setup is refused while a password is stored");
    CHECK(auth_decide(&b, AUTH_POLICY_PROTECTED, true, NULL, NULL, true, 0, 0, NULL) == AUTH_DENY_UNAUTH, "and so are protected calls");
    /* failed write keeps the previous record (NVS commit semantics) */
    nvs.fail_write = true;
    auth_t c = a;
    auth_reset_password(&c);
    CHECK(auth_store_save_b(&c, &be) == AUTH_E_IO, "write failure is reported");
    CHECK(auth_store_load_b(&b, &be) == AUTH_LOAD_OK && b.kind == AUTH_SET, "old record intact");
    nvs.fail_write = false;
    /* corrupted blob / read error fail closed */
    nvs.data[10] ^= 1;
    CHECK(auth_store_load_b(&b, &be) == AUTH_LOAD_CORRUPT && b.kind == AUTH_CORRUPT, "corrupt blob -> fail closed");
    nvs.n = AUTH_FILE_MAX + 1;
    CHECK(auth_store_load_b(&b, &be) == AUTH_LOAD_CORRUPT, "read error (blob too large for the buffer) -> fail closed");
    mem_er(&nvs);
    CHECK(auth_store_load_b(&b, &be) == AUTH_LOAD_MISSING, "erased");
    /* a serialisation that does not fit its buffer reports 0 (this is what auth_store_save_b turns into AUTH_E_IO) */
    char small[64];
    CHECK(auth_serialize(&a, small, sizeof(small)) == 0 && auth_serialize(&a, small, 1) == 0 && auth_serialize(&a, small, 0) == 0, "too-small buffer -> 0");
    /* the largest possible record (8 tokens with maximal names, large ids) still fits AUTH_FILE_MAX and saves */
    auth_t big;
    auth_init(&big);
    auth_set_password(&big, PW, strlen(PW), IT);
    char nm[AUTH_TOKEN_NAME_MAX + 1];
    memset(nm, 'n', AUTH_TOKEN_NAME_MAX);
    for (int i = 0; i < AUTH_MAX_TOKENS; i++) CHECK(auth_token_create(&big, nm, AUTH_TOKEN_NAME_MAX, 4000000000u, tok, NULL) == AUTH_OK, "token %d", i);
    big.next_token_id = 4000000000u;
    char *bb = malloc(AUTH_FILE_MAX + 2);
    size_t bn = auth_serialize(&big, bb, AUTH_FILE_MAX + 1);
    CHECK(bn > 0 && bn < AUTH_FILE_MAX, "maximal record fits with room to spare (%zu of %d)", bn, AUTH_FILE_MAX);
    free(bb);
    mem_er(&nvs);
    CHECK(auth_store_save_b(&big, &be) == AUTH_OK && auth_store_load_b(&b, &be) == AUTH_LOAD_OK && auth_token_count(&b) == AUTH_MAX_TOKENS, "maximal record round-trips");
}

/* ------------------------------------------------------------------ physical reset (REQ-0642) */
static void test_reset(void)
{
    auth_reset_t m;
    const uint8_t B = AUTH_RESET_BUTTON_ID, O = 0x07;
    auth_reset_init(&m, 0);
    CHECK(auth_reset_window_open(&m, 0) && auth_reset_window_open(&m, 59999) && !auth_reset_window_open(&m, 60000), "window = first 60 s");
    CHECK(auth_reset_claims(&m, B, 1000) && !auth_reset_claims(&m, O, 1000), "inside the window only the reset button is claimed");
    CHECK(!auth_reset_claims(&m, B, 61000), "after the window the button belongs to the user's actions again");
    /* happy path */
    CHECK(auth_reset_button(&m, B, true, 5000) == AUTH_RST_HOLDING, "press starts HOLDING");
    CHECK(auth_reset_held_ms(&m, 8000) == 3000, "progress");
    CHECK(auth_reset_tick(&m, 14999) == AUTH_RST_HOLDING, "9.999 s is not enough");
    CHECK(auth_reset_held_ms(&m, 99999) == AUTH_RESET_HOLD_MS, "progress clamps");
    CHECK(auth_reset_tick(&m, 15000) == AUTH_RST_CONFIRM, "10 s held -> confirmation");
    CHECK(auth_reset_confirm_left_ms(&m, 20000) == 10000, "confirm countdown");
    CHECK(auth_reset_button(&m, B, false, 15500) == AUTH_RST_CONFIRM, "releasing the button keeps the confirmation open");
    CHECK(auth_reset_claims(&m, O, 16000), "other buttons are swallowed while confirming");
    CHECK(auth_reset_button(&m, B, true, 20000) == AUTH_RST_DONE, "pressing again confirms");
    auth_reset_ack(&m);
    CHECK(m.state == AUTH_RST_IDLE && !auth_reset_window_open(&m, 20001), "done: window closed again");
    /* released early */
    auth_reset_init(&m, 0);
    auth_reset_button(&m, B, true, 1000);
    CHECK(auth_reset_button(&m, B, false, 9000) == AUTH_RST_IDLE, "released before 10 s cancels");
    CHECK(auth_reset_tick(&m, 20000) == AUTH_RST_IDLE, "stays idle");
    /* another button during the hold */
    auth_reset_button(&m, B, true, 1000);
    CHECK(auth_reset_button(&m, O, true, 2000) == AUTH_RST_IDLE, "another button cancels the hold");
    CHECK(auth_reset_button(&m, O, false, 2100) == AUTH_RST_IDLE, "its release changes nothing");
    /* confirmation timeout and cancel */
    auth_reset_button(&m, B, true, 3000);
    auth_reset_tick(&m, 13000);
    CHECK(m.state == AUTH_RST_CONFIRM, "confirm again");
    CHECK(auth_reset_tick(&m, 13000 + AUTH_RESET_CONFIRM_MS - 1) == AUTH_RST_CONFIRM && auth_reset_tick(&m, 13000 + AUTH_RESET_CONFIRM_MS) == AUTH_RST_IDLE, "15 s confirmation timeout");
    CHECK(auth_reset_confirm_left_ms(&m, 14000) == 0 && auth_reset_held_ms(&m, 14000) == 0, "idle: no progress");
    auth_reset_button(&m, B, true, 40000);   /* still inside the 60 s window: can try again */
    auth_reset_tick(&m, 50000);
    CHECK(auth_reset_button(&m, O, true, 51000) == AUTH_RST_IDLE, "another button cancels the confirmation");
    /* window */
    auth_reset_init(&m, 0);
    CHECK(auth_reset_button(&m, B, true, 61000) == AUTH_RST_IDLE, "press after the window is ignored");
    auth_reset_button(&m, B, false, 61100);
    auth_reset_button(&m, B, true, 59000);   /* a hold begun in the window may finish after it */
    CHECK(m.state == AUTH_RST_HOLDING && auth_reset_tick(&m, 69000) == AUTH_RST_CONFIRM, "hold started in the window completes");
    /* reconnect reopens the window, disconnect cancels */
    auth_reset_connected(&m, 200000);
    CHECK(m.state == AUTH_RST_IDLE && auth_reset_window_open(&m, 230000) && !auth_reset_window_open(&m, 260000), "window restarts when the Loupedeck connects");
    CHECK(!auth_reset_window_open(&m, 100000), "clock before the window start is closed");
    auth_reset_button(&m, B, true, 210000);
    auth_reset_disconnected(&m);
    CHECK(m.state == AUTH_RST_IDLE, "disconnect cancels");
    auth_reset_button(&m, B, true, 211000); auth_reset_tick(&m, 221000); auth_reset_button(&m, B, true, 222000);
    CHECK(m.state == AUTH_RST_DONE, "reached DONE");
    auth_reset_disconnected(&m);
    CHECK(m.state == AUTH_RST_DONE, "a confirmed reset is not undone by a disconnect");
    CHECK(auth_reset_button(&m, B, true, 223000) == AUTH_RST_DONE, "DONE ignores buttons");
    CHECK(!auth_reset_claims(&m, O, 223000), "DONE does not claim other buttons");
}

int main(void)
{
    test_crypto();
    test_primitives();
    test_password_rules();
    test_password_state();
    test_record();
    test_sessions();
    test_tokens();
    test_backoff();
    test_headers();
    test_decide();
    test_store();
    test_setup_code();
    test_selftest();
    test_backend_roundtrip();
    test_reset();
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
