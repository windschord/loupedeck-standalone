/*
 * Physical password reset state machine (REQ-0642), pure logic. Fed with button events and a periodic tick.
 *
 *   window: only within AUTH_RESET_WINDOW_MS after boot, or after the Loupedeck (re)connects if that is later
 *   hold:   the reset button must be held for AUTH_RESET_HOLD_MS, starting inside the window
 *   confirm: pressing the same button again within AUTH_RESET_CONFIRM_MS confirms; timeout / other button / release
 *            before the hold completes cancels.
 * Reset button: round button 7 (the rightmost of the eight under the display; hardware id 0x0e).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUTH_RESET_WINDOW_MS   60000u
#define AUTH_RESET_HOLD_MS     10000u
#define AUTH_RESET_CONFIRM_MS  15000u
#define AUTH_RESET_BUTTON_ID   0x0e   /* LD_ID_BUTTON_LAST: round button index 7 */

typedef enum { AUTH_RST_IDLE = 0, AUTH_RST_HOLDING, AUTH_RST_CONFIRM, AUTH_RST_DONE } auth_rst_state_t;

typedef struct {
    auth_rst_state_t state;
    uint64_t window_start_ms;
    uint64_t press_ms;
    uint64_t confirm_deadline_ms;
} auth_reset_t;

void auth_reset_init(auth_reset_t *m, uint64_t boot_ms);
/** The Loupedeck connected (again): the window restarts, a sequence in progress is cancelled. */
void auth_reset_connected(auth_reset_t *m, uint64_t now_ms);
void auth_reset_disconnected(auth_reset_t *m);
bool auth_reset_window_open(const auth_reset_t *m, uint64_t now_ms);
/** Should this button event be swallowed (not passed on to actions/scripts)? */
bool auth_reset_claims(const auth_reset_t *m, uint8_t button_id, uint64_t now_ms);
auth_rst_state_t auth_reset_button(auth_reset_t *m, uint8_t button_id, bool pressed, uint64_t now_ms);
auth_rst_state_t auth_reset_tick(auth_reset_t *m, uint64_t now_ms);
/** After AUTH_RST_DONE was acted upon. */
void auth_reset_ack(auth_reset_t *m);
/** UI helpers: ms held so far (HOLDING) / ms left to confirm (CONFIRM), 0 otherwise. */
uint32_t auth_reset_held_ms(const auth_reset_t *m, uint64_t now_ms);
uint32_t auth_reset_confirm_left_ms(const auth_reset_t *m, uint64_t now_ms);

#ifdef __cplusplus
}
#endif
