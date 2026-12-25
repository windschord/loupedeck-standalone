/*
 * Firmware glue around the pure auth core: owns the one auth_t (mutex), the credential record in NVS, the
 * physical-reset state machine and its 200 ms timer. See docs/AUTH.md. PBKDF2 runs OUTSIDE the data lock.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "auth_core.h"
#include "auth_reset.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Seed the RNG, run the PBKDF2 self-test (failure: AUTH_CORRUPT, fail closed), load the credential record from NVS (call
 *  after nvs_flash_init()), create the reset timer. nvs_was_erased: nvs_flash_erase() ran at boot, so any stored
 *  credentials are gone: logged as an error and shown on the device ("CREDENTIALS LOST") until a password is set. */
esp_err_t auth_service_init(bool nvs_was_erased);
auth_kind_t auth_service_kind(void);

auth_decision_t auth_service_decide(auth_policy_t policy, bool mutating, const char *cookie_hdr, const char *authz_hdr,
                                    bool csrf_ok, auth_who_t *who);

/** First password, only with the one-time code shown on the Loupedeck screen. AUTH_E_STATE if a password exists (or the
 *  record is corrupt), AUTH_E_WAIT (*wait_ms) while backed off, AUTH_E_BADCODE (wrong/missing code; counts toward the
 *  backoff and toward the code's attempt limit), AUTH_E_LOCKED (setup closed after AUTH_SETUP_CODE_MAX_FAILS wrong codes since boot; the physical button reopens it), AUTH_E_PW_* for a bad password, AUTH_E_IO if it could not be saved. Creates a session. */
auth_err_t auth_service_setup(const char *pw, size_t len, const char *code, size_t code_len, uint32_t ip,
                              char sid[AUTH_SESSION_ID_LEN + 1], uint32_t *wait_ms);
/** AUTH_OK + session, AUTH_E_WAIT (*wait_ms), AUTH_E_BADPW (*wait_ms = wait now in force), AUTH_E_STATE (no password). */
auth_err_t auth_service_login(const char *pw, size_t len, uint32_t ip, char sid[AUTH_SESSION_ID_LEN + 1], uint32_t *wait_ms);
/** Needs the current password (same backoff as login). Drops every session. */
auth_err_t auth_service_change_password(const char *cur, size_t cur_len, const char *neu, size_t new_len, uint32_t ip, uint32_t *wait_ms);
void auth_service_logout(const char *sid, size_t len);

typedef struct { uint32_t id, created, last_used; char name[AUTH_TOKEN_NAME_MAX + 1]; } auth_token_info_t;
int auth_service_token_list(auth_token_info_t *out, int max);
auth_err_t auth_service_token_create(const char *name, size_t len, char token[AUTH_TOKEN_STR_LEN + 1], uint32_t *id);
auth_err_t auth_service_token_revoke(uint32_t id);

/** "The state / button press API needs no credentials" (AUTH_POLICY_OPERATION, REQ-0034). Off by default; kept in NVS next to the
 *  credentials. A password reset turns it off. AUTH_E_STATE unless a password is set, AUTH_E_IO if it could not be saved. */
bool auth_service_ops_open(void);
auth_err_t auth_service_set_ops_open(bool open);

/** Let a browser set the wall clock once (the device has no RTC/SNTP); only values after 2024-01-01 are taken. */
void auth_service_clock_hint(uint32_t unix_s);
uint32_t auth_service_wallclock(void);

/* ---- physical reset ---- */
typedef enum {
    AUTH_RESET_SAVED,
    AUTH_RESET_NOT_SAVED,       /* the password is cleared, but only until the next restart: NVS could not be written */
    AUTH_RESET_FAILED,          /* nothing was changed (no memory, or the crypto self-test failed at boot) */
} auth_reset_result_t;
typedef struct {
    auth_rst_state_t state;
    uint32_t held_ms, confirm_left_ms;
    bool done_recent;           /* the reset happened a moment ago (show the result) */
    auth_reset_result_t result; /* ... and how it ended */
    bool reset_unsaved;         /* NOT_SAVED, and no password has been saved since */
    bool setup_active;          /* no password yet: show the one-time setup code */
    bool setup_locked;          /* no password yet, too many wrong codes: show SETUP LOCKED, the button reopens */
    bool creds_lost;            /* NVS was erased at boot and no password has been set since */
    char setup_code[AUTH_SETUP_CODE_LEN + 1];
} auth_reset_view_t;
/** Feed a Loupedeck button event. true = swallow it (it belongs to the reset sequence). */
bool auth_service_button(uint8_t id, bool pressed);
void auth_service_ld_connected(bool connected);
/** The password was reset, but a restart brings the old one back: NVS could not be written, and no new password was saved since. */
bool auth_service_reset_unsaved(void);
void auth_service_reset_view(auth_reset_view_t *v);
/** Called (from the timer task) when the reset display changes; keep it short (e.g. xTaskNotify). */
void auth_service_set_ui_notify(void (*fn)(void));

#ifdef __cplusplus
}
#endif
