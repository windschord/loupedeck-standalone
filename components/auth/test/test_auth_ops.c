/*
 * Host tests of the API that the owner may open to everyone on the LAN (AUTH_POLICY_OPERATION). Separate from test_auth.c, whose
 * requirement ids are from an older register: scripts/reqctl.py trace reads this file.
 */
#include <stdio.h>
#include <string.h>
#include "auth_core.h"

static int g_checks, g_fail;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define IT 1000u   /* fast iteration count for tests */
#define PW "correct-horse-battery"
#define SEC 1000ull

/* REQ-0020 / REQ-0034: the owner may open the state / button press endpoints; nothing else changes */
static void test_operation_policy(void)
{
    auth_t a;
    auth_init(&a);
    auth_who_t w;
    char tok[AUTH_TOKEN_STR_LEN + 1], sid[AUTH_SESSION_ID_LEN + 1], ck[120], ah[120];
    const uint64_t now = 100 * SEC;
#define D(pol, mut, cookie, authz, csrf) auth_decide(&a, pol, mut, cookie, authz, csrf, now, 50, &w)
    CHECK(!a.ops_open, "default: credentials needed");
    a.ops_open = true;
    CHECK(D(AUTH_POLICY_OPERATION, false, NULL, NULL, true) == AUTH_DENY_SETUP_REQUIRED, "no password yet: closed even if open is set");
    a.ops_open = false;
    auth_set_password(&a, PW, strlen(PW), IT);
    auth_token_create(&a, "k8s", 3, 1, tok, NULL);
    auth_session_create(&a, now, sid);
    snprintf(ah, sizeof(ah), "Bearer %s", tok);
    snprintf(ck, sizeof(ck), "ldsid=%s", sid);
    for (int open = 0; open <= 1; open++) {
        a.ops_open = open;
        /* with credentials: exactly like PROTECTED */
        CHECK(D(AUTH_POLICY_OPERATION, false, ck, NULL, false) == AUTH_ALLOW && w.via == AUTH_VIA_SESSION, "open=%d: session GET", open);
        CHECK(D(AUTH_POLICY_OPERATION, true, ck, NULL, true) == AUTH_ALLOW && w.via == AUTH_VIA_SESSION, "open=%d: session POST", open);
        CHECK(D(AUTH_POLICY_OPERATION, true, ck, NULL, false) == AUTH_DENY_CSRF, "open=%d: session POST keeps the CSRF check", open);
        CHECK(D(AUTH_POLICY_OPERATION, true, NULL, ah, false) == AUTH_ALLOW && w.via == AUTH_VIA_TOKEN, "open=%d: token POST", open);
        CHECK(D(AUTH_POLICY_OPERATION, false, NULL, "Bearer ldt_bad", true) == AUTH_DENY_UNAUTH, "open=%d: wrong token refused", open);
        /* without: only while open, never without the CSRF check */
        CHECK(D(AUTH_POLICY_OPERATION, false, NULL, NULL, true) == (open ? AUTH_ALLOW : AUTH_DENY_UNAUTH) && w.via == AUTH_VIA_NONE, "open=%d: anonymous GET", open);
        CHECK(D(AUTH_POLICY_OPERATION, true, NULL, NULL, true) == (open ? AUTH_ALLOW : AUTH_DENY_UNAUTH) && w.via == AUTH_VIA_NONE, "open=%d: anonymous POST", open);
        CHECK(D(AUTH_POLICY_OPERATION, true, NULL, NULL, false) == (open ? AUTH_DENY_CSRF : AUTH_DENY_UNAUTH), "open=%d: anonymous POST without the CSRF header", open);
        CHECK(D(AUTH_POLICY_OPERATION, false, "ldsid=garbage", NULL, true) == (open ? AUTH_ALLOW : AUTH_DENY_UNAUTH) && w.via == AUTH_VIA_NONE, "open=%d: an unknown cookie counts as anonymous", open);
        CHECK(auth_decide(&a, AUTH_POLICY_OPERATION, false, ck, NULL, true, now + AUTH_SESSION_MAX_MS + SEC, 50, &w) == (open ? AUTH_ALLOW : AUTH_DENY_UNAUTH) &&
              w.via == AUTH_VIA_NONE, "open=%d: an expired session counts as anonymous", open);
        auth_session_create(&a, now, sid);
        snprintf(ck, sizeof(ck), "ldsid=%s", sid);
        /* everything else stays closed */
        CHECK(D(AUTH_POLICY_PROTECTED, false, NULL, NULL, true) == AUTH_DENY_UNAUTH, "open=%d: protected GET", open);
        CHECK(D(AUTH_POLICY_PROTECTED, true, NULL, NULL, true) == AUTH_DENY_UNAUTH, "open=%d: protected POST", open);
        CHECK(D(AUTH_POLICY_SESSION_ONLY, true, NULL, NULL, true) == AUTH_DENY_UNAUTH, "open=%d: session-only", open);
        CHECK(D(AUTH_POLICY_SESSION_ONLY, true, NULL, ah, true) == AUTH_DENY_SESSION_REQUIRED, "open=%d: session-only with a token", open);
        CHECK(D(AUTH_POLICY_SETUP, true, NULL, NULL, true) == AUTH_DENY_ALREADY_SET, "open=%d: setup", open);
    }
    a.kind = AUTH_CORRUPT;
    CHECK(D(AUTH_POLICY_OPERATION, false, NULL, NULL, true) == AUTH_DENY_CORRUPT, "corrupt record: closed even if open is set");
    a.kind = AUTH_SET;
    auth_reset_password(&a);
    CHECK(!a.ops_open, "a password reset closes it");
#undef D
}

int main(void)
{
    test_operation_policy();
    printf("test_auth_ops: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
