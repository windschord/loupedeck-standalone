#include "auth_reset.h"
#include <string.h>

void auth_reset_init(auth_reset_t *m, uint64_t boot_ms)
{
    memset(m, 0, sizeof(*m));
    m->window_start_ms = boot_ms;
}

void auth_reset_connected(auth_reset_t *m, uint64_t now_ms)
{
    m->state = AUTH_RST_IDLE;
    m->window_start_ms = now_ms;
}

void auth_reset_disconnected(auth_reset_t *m)
{
    if (m->state != AUTH_RST_DONE) {
        m->state = AUTH_RST_IDLE;
    }
}

bool auth_reset_window_open(const auth_reset_t *m, uint64_t now_ms)
{
    return now_ms >= m->window_start_ms && now_ms - m->window_start_ms < AUTH_RESET_WINDOW_MS;
}

bool auth_reset_claims(const auth_reset_t *m, uint8_t button_id, uint64_t now_ms)
{
    if (button_id != AUTH_RESET_BUTTON_ID) {
        return m->state != AUTH_RST_IDLE && m->state != AUTH_RST_DONE;   /* any button cancels: do not also run its action */
    }
    return m->state != AUTH_RST_IDLE || auth_reset_window_open(m, now_ms);
}

auth_rst_state_t auth_reset_button(auth_reset_t *m, uint8_t button_id, bool pressed, uint64_t now_ms)
{
    bool ours = button_id == AUTH_RESET_BUTTON_ID;
    switch (m->state) {
    case AUTH_RST_IDLE:
        if (ours && pressed && auth_reset_window_open(m, now_ms)) {
            m->state = AUTH_RST_HOLDING;
            m->press_ms = now_ms;
        }
        break;
    case AUTH_RST_HOLDING:
        if ((ours && !pressed) || (!ours && pressed)) {
            m->state = AUTH_RST_IDLE;   /* released early / another button */
        }
        break;
    case AUTH_RST_CONFIRM:
        if (pressed) {
            m->state = ours ? AUTH_RST_DONE : AUTH_RST_IDLE;
        }
        break;
    case AUTH_RST_DONE:
        break;
    }
    return m->state;
}

auth_rst_state_t auth_reset_tick(auth_reset_t *m, uint64_t now_ms)
{
    if (m->state == AUTH_RST_HOLDING && now_ms - m->press_ms >= AUTH_RESET_HOLD_MS) {
        m->state = AUTH_RST_CONFIRM;
        m->confirm_deadline_ms = now_ms + AUTH_RESET_CONFIRM_MS;
    } else if (m->state == AUTH_RST_CONFIRM && now_ms >= m->confirm_deadline_ms) {
        m->state = AUTH_RST_IDLE;
    }
    return m->state;
}

void auth_reset_ack(auth_reset_t *m)
{
    m->state = AUTH_RST_IDLE;
    m->window_start_ms = UINT64_MAX / 2;   /* window closed until the next boot / reconnect */
}

uint32_t auth_reset_held_ms(const auth_reset_t *m, uint64_t now_ms)
{
    if (m->state != AUTH_RST_HOLDING || now_ms < m->press_ms) {
        return 0;
    }
    uint64_t d = now_ms - m->press_ms;
    return d > AUTH_RESET_HOLD_MS ? AUTH_RESET_HOLD_MS : (uint32_t)d;
}

uint32_t auth_reset_confirm_left_ms(const auth_reset_t *m, uint64_t now_ms)
{
    if (m->state != AUTH_RST_CONFIRM || now_ms >= m->confirm_deadline_ms) {
        return 0;
    }
    return (uint32_t)(m->confirm_deadline_ms - now_ms);
}
