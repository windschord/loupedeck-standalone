/*
 * Web UI / API authentication, pure logic (no ESP-IDF headers; unit tested on the host, components/auth/test).
 * Requirements: REQ-0113, REQ-0636..0642 (docs/requirements/network.yaml), issue #14 / #21.
 *
 *  - one password (PBKDF2-HMAC-SHA256, per-record salt + iteration count), no default password
 *  - browser sessions: 256-bit random id in a cookie; only SHA-256(id) is kept, in RAM (a reboot drops them)
 *  - named API tokens ("ldt_" + 256-bit hex): only SHA-256(token) is persisted
 *  - exponential, bounded login backoff (per client IP and global)
 *  - the request decision (auth_decide) incl. the CSRF rule for cookie-authenticated mutating requests
 * Nothing here logs; secrets are wiped from stack buffers after use.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "auth_crypto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- tunables ---- */
#define AUTH_PW_MIN_LEN        12          /* REQ-0637: length is the only rule */
#define AUTH_PW_MAX_LEN        128
#define AUTH_SALT_LEN          16
/* Cost of a new password hash. Stored in every record, so it can be raised later (records with a lower count are
 * re-hashed on the next successful login). 100k: see docs/AUTH.md for the reasoning (not yet measured on the device). */
#define AUTH_PBKDF2_ITERATIONS 100000u
#define AUTH_PBKDF2_ITER_MIN   1000u       /* a record below this is rejected as malformed */
#define AUTH_PBKDF2_ITER_MAX   10000000u
#define AUTH_MAX_TOKENS        8
#define AUTH_TOKEN_NAME_MAX    32          /* bytes of UTF-8 */
#define AUTH_TOKEN_PREFIX      "ldt_"
#define AUTH_TOKEN_STR_LEN     (4 + 64)    /* prefix + 32 bytes hex */
#define AUTH_MAX_SESSIONS      8
#define AUTH_SESSION_ID_LEN    64          /* 32 bytes hex */
#define AUTH_SESSION_IDLE_MS   (2ull * 3600 * 1000)    /* dropped after 2 h without a request */
#define AUTH_SESSION_MAX_MS    (12ull * 3600 * 1000)   /* and in any case after 12 h */
#define AUTH_COOKIE_NAME       "ldsid"
#define AUTH_BO_IPS            8
#define AUTH_BO_IP_FREE        2           /* failures from one IP before the wait starts */
#define AUTH_BO_IP_BASE_MS     1000u
#define AUTH_BO_IP_CAP_MS      300000u     /* 5 min */
#define AUTH_BO_GLOBAL_FREE    9
#define AUTH_BO_GLOBAL_BASE_MS 1000u
#define AUTH_BO_GLOBAL_CAP_MS  60000u      /* 1 min */
#define AUTH_BO_FORGET_MS      (3600ull * 1000)  /* idle entries are forgotten after 1 h */
#define AUTH_FILE_MAX          4096
#define AUTH_SETUP_CODE_LEN    6           /* one-time code shown on the Loupedeck screen while no password is set */
#define AUTH_SETUP_CODE_TRIES  5           /* wrong codes before a new one is generated */
#define AUTH_SETUP_CODE_MAX_FAILS 20       /* wrong codes in total (since boot / the last physical unlock) before setup is closed */
#define AUTH_TRUSTED_IPS       4           /* IPs that logged in since boot: only the per-IP backoff applies to them */

typedef enum {
    AUTH_OK = 0,
    AUTH_E_ARG = -1,
    AUTH_E_FULL = -2,
    AUTH_E_NOTFOUND = -3,
    AUTH_E_CRYPTO = -4,
    AUTH_E_FORMAT = -5,
    AUTH_E_CHECKSUM = -6,
    AUTH_E_STATE = -7,
    AUTH_E_IO = -8,
    AUTH_E_PW_SHORT = -9,
    AUTH_E_PW_LONG = -10,
    AUTH_E_PW_CHARS = -11,
    AUTH_E_NAME = -12,
    AUTH_E_WAIT = -13,      /* service: login refused, backoff in force */
    AUTH_E_BADPW = -14,     /* service: wrong password */
    AUTH_E_BADCODE = -15,   /* service: missing/wrong one-time setup code */
    AUTH_E_LOCKED = -16,    /* service: setup closed after too many wrong codes (physical button reopens it) */
    AUTH_E_SELFTEST = -17,  /* crypto known-answer test failed */
} auth_err_t;

typedef enum { AUTH_UNSET = 0, AUTH_SET, AUTH_CORRUPT } auth_kind_t;

typedef struct {
    uint32_t iterations;
    uint8_t salt[AUTH_SALT_LEN];
    uint8_t hash[AUTH_HASH_LEN];
} auth_pw_rec_t;

typedef struct {
    bool used;
    uint32_t id;                        /* never reused */
    char name[AUTH_TOKEN_NAME_MAX + 1];
    uint32_t created;                   /* unix seconds, 0 = unknown */
    uint32_t last_used;                 /* unix seconds, RAM only (not persisted), 0 = never/unknown */
    uint8_t hash[AUTH_HASH_LEN];        /* SHA-256 of the token string */
} auth_token_t;

typedef struct {
    bool used;
    uint8_t id_hash[AUTH_HASH_LEN];     /* SHA-256 of the session id (cookie value) */
    uint64_t created_ms, last_ms;
} auth_session_t;

typedef struct {
    bool used;
    uint32_t ip;
    uint32_t fails;
    uint64_t until_ms, last_ms;
} auth_bo_t;

typedef struct {
    auth_kind_t kind;
    auth_pw_rec_t pw;                   /* valid when kind == AUTH_SET */
    uint32_t next_token_id;
    auth_token_t tokens[AUTH_MAX_TOKENS];
    auth_session_t sessions[AUTH_MAX_SESSIONS];   /* RAM only */
    auth_bo_t bo_ip[AUTH_BO_IPS];                 /* RAM only */
    auth_bo_t bo_global;                          /* RAM only */
    char setup_code[AUTH_SETUP_CODE_LEN + 1];     /* RAM only; valid while kind == AUTH_UNSET and setup_code_valid */
    bool setup_code_valid;
    uint32_t setup_fails;                         /* wrong codes since the current code was generated */
    uint32_t setup_fails_total;                   /* wrong codes since boot / the last physical unlock */
    bool setup_locked;                            /* setup_fails_total reached AUTH_SETUP_CODE_MAX_FAILS */
    uint32_t trusted_ip[AUTH_TRUSTED_IPS];        /* RAM only: IPs with a successful login since boot (0 = free slot) */
    uint32_t trusted_next;
    bool ops_open;                                /* AUTH_POLICY_OPERATION endpoints need no credentials (owner's setting, default off) */
} auth_t;

/* ---- primitives ---- */
void auth_wipe(void *p, size_t n);
bool auth_ct_equal(const void *a, const void *b, size_t n);     /* constant time in n */
size_t auth_hex_encode(const uint8_t *in, size_t n, char *out, size_t cap);  /* NUL-terminates; returns chars or 0 */
bool auth_hex_decode(const char *hex, size_t hex_len, uint8_t *out, size_t n);  /* exactly 2n hex digits */
bool auth_utf8_valid(const char *s, size_t n);

/** Known-answer test of the PBKDF2 backend (RFC 7914 c=1, 64 bytes; RFC 6070-style SHA-256 c=2). The firmware runs it
 *  at boot and refuses all credentials (AUTH_CORRUPT) if it fails. AUTH_OK or AUTH_E_SELFTEST. */
auth_err_t auth_crypto_selftest(void);

/* ---- state ---- */
void auth_init(auth_t *a);                                       /* AUTH_UNSET, empty */
/** REQ-0637: bytes 0x21..0x7E only, AUTH_PW_MIN_LEN..AUTH_PW_MAX_LEN; AUTH_OK or AUTH_E_PW_*. No complexity rules. */
auth_err_t auth_password_check(const char *pw, size_t len);
/** Hash and install a new password (random salt). Drops every session; tokens are kept. */
auth_err_t auth_set_password(auth_t *a, const char *pw, size_t len, uint32_t iterations);
/** true iff the state is AUTH_SET and pw matches (constant-time compare of the derived hash). */
bool auth_verify_password(const auth_t *a, const char *pw, size_t len);
/* ---- one-time setup code (owner verification for the initial password, REQ-0636) ---- */
/** Generate a code if the state is AUTH_UNSET and there is none (boot, after a physical reset). */
auth_err_t auth_setup_code_ensure(auth_t *a);
/** Always generate a fresh code (AUTH_UNSET only). */
auth_err_t auth_setup_code_regen(auth_t *a);
/** Constant-time compare. A wrong/missing code counts; after AUTH_SETUP_CODE_TRIES wrong ones a new code is generated
 *  (*rotated = true); after AUTH_SETUP_CODE_MAX_FAILS in total setup is locked (no code, nothing accepted) until
 *  auth_setup_unlock(). Never true unless AUTH_UNSET with a valid code. */
bool auth_setup_code_check(auth_t *a, const char *code, size_t len, bool *rotated);

bool auth_setup_is_locked(const auth_t *a);
/** Physical button: clear the cumulative counter and the lock, generate a fresh code (AUTH_UNSET only). */
auth_err_t auth_setup_unlock(auth_t *a);

/** The stored record uses fewer iterations than the current constant (re-hash on the next successful login). */
bool auth_needs_rehash(const auth_t *a);
/** Physical reset: forget the password and all sessions, KEEP the tokens. A corrupt state is cleared completely. */
void auth_reset_password(auth_t *a);

/* ---- persistence record (text, see docs/AUTH.md) ---- */
/** Serialise the persistent part (password record + tokens). Returns the length (without NUL) or 0 if cap is too small. */
size_t auth_serialize(const auth_t *a, char *out, size_t cap);
/** Parse; on error *a is left untouched. */
auth_err_t auth_parse(auth_t *a, const char *text, size_t len);

/* ---- sessions (RAM) ---- */
auth_err_t auth_session_create(auth_t *a, uint64_t now_ms, char out_id[AUTH_SESSION_ID_LEN + 1]);
bool auth_session_check(auth_t *a, const char *id, size_t len, uint64_t now_ms);   /* also refreshes the idle timer */
void auth_session_destroy(auth_t *a, const char *id, size_t len);
void auth_sessions_clear(auth_t *a);
int auth_session_count(const auth_t *a, uint64_t now_ms);

/* ---- API tokens ---- */
auth_err_t auth_token_name_check(const char *name, size_t len);
/** Creates a token; the plaintext (AUTH_TOKEN_STR_LEN chars) is returned once in out_token. */
auth_err_t auth_token_create(auth_t *a, const char *name, size_t name_len, uint32_t now_unix,
                             char out_token[AUTH_TOKEN_STR_LEN + 1], uint32_t *out_id);
/** Valid token? Updates last_used (RAM). */
bool auth_token_check(auth_t *a, const char *tok, size_t len, uint32_t now_unix, uint32_t *out_id);
auth_err_t auth_token_revoke(auth_t *a, uint32_t id);
int auth_token_count(const auth_t *a);

/* ---- login backoff ---- */
/** Milliseconds the client must still wait (0 = may try). Check BEFORE verifying; a refused attempt is not counted.
 *  The global backoff is not applied to an IP that logged in successfully since boot (so an anonymous client cannot
 *  keep the owner out); the per-IP backoff always is. */
uint32_t auth_login_wait_ms(const auth_t *a, uint32_t ip, uint64_t now_ms);
/** Record a failure; returns the wait now in force. */
uint32_t auth_login_failed(auth_t *a, uint32_t ip, uint64_t now_ms);
void auth_login_ok(auth_t *a, uint32_t ip);          /* also remembers ip as trusted (last AUTH_TRUSTED_IPS) */
bool auth_ip_trusted(const auth_t *a, uint32_t ip);
uint32_t auth_backoff_delay_ms(uint32_t fails, uint32_t free_fails, uint32_t base_ms, uint32_t cap_ms);

/* ---- request decision ---- */
typedef enum {
    AUTH_POLICY_PUBLIC = 0,   /* GET /, /api/health, /api/auth/status: no credentials */
    AUTH_POLICY_PUBLIC_CSRF,  /* POST login/logout: no credentials, but the CSRF rule applies */
    AUTH_POLICY_SETUP,        /* POST /api/auth/setup: only while no password is set */
    AUTH_POLICY_PROTECTED,    /* everything else: session cookie OR Bearer token */
    AUTH_POLICY_OPERATION,    /* state / button press: like PROTECTED, but open to anyone while ops_open is set (REQ-0034) */
    AUTH_POLICY_SESSION_ONLY, /* password change, token management: a password session only (a token cannot mint tokens) */
} auth_policy_t;

typedef enum {
    AUTH_ALLOW = 0,
    AUTH_DENY_UNAUTH,          /* 401 */
    AUTH_DENY_SETUP_REQUIRED,  /* 401 {"error":"setup_required"}: no password yet */
    AUTH_DENY_CSRF,            /* 403 */
    AUTH_DENY_ALREADY_SET,     /* 409: setup endpoint while a password exists */
    AUTH_DENY_SESSION_REQUIRED,/* 403: a Bearer token on a session-only endpoint */
    AUTH_DENY_CORRUPT,         /* 503: credential file unreadable; only the physical reset recovers */
} auth_decision_t;

typedef enum { AUTH_VIA_NONE = 0, AUTH_VIA_SESSION, AUTH_VIA_TOKEN } auth_via_t;
typedef struct { auth_via_t via; uint32_t token_id; } auth_who_t;

/** Value of cookie `name` in a Cookie header. false if absent or longer than cap-1. */
bool auth_cookie_get(const char *hdr, const char *name, char *out, size_t cap);
/** "Bearer <token>" (scheme case-insensitive). */
bool auth_bearer_get(const char *hdr, const char **tok, size_t *len);
/** Set-Cookie value for a new session / for logout. Returns length or 0 if cap is too small. */
size_t auth_cookie_set_str(char *out, size_t cap, const char *session_id);
size_t auth_cookie_clear_str(char *out, size_t cap);

/**
 * mutating = POST/PUT/DELETE; csrf_ok = webui_csrf_ok() (X-LD-Request + Origin==Host).
 * A Bearer request needs no CSRF check unless the request also carries our session cookie. An OPERATION request that is
 * only allowed because of ops_open always needs it (who->via stays AUTH_VIA_NONE); a wrong Bearer token is still refused.
 */
auth_decision_t auth_decide(auth_t *a, auth_policy_t policy, bool mutating, const char *cookie_hdr,
                            const char *authz_hdr, bool csrf_ok, uint64_t now_ms, uint32_t now_unix, auth_who_t *who);

#ifdef __cplusplus
}
#endif
