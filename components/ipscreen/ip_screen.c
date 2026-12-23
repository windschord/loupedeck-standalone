#include "ip_screen.h"
#include <stdio.h>
#include <string.h>
#include "ip_screen_data.h"

#define TEXT_COLS  4
#define TEXT_ROWS  3
#define HOST_CELLS (TEXT_COLS - 1)
#define HOST_CHARS 11       /* what fits on one line of a key in the small font: "-standalone" */
#define HOST_BREAK_MAX 20   /* longer parts are cut anywhere, so that every host name fits */

#define WHITE  0xffff
#define BLACK  0x0000
#define ORANGE 0xfd20
#define RED    0xc000

/* ------------------------------------------------------------------ input */

void ip_screen_reset(ip_screen_t *m)
{
    memset(m, 0, sizeof(*m));
}

static void open_screen(ip_screen_t *m, uint64_t now_ms)
{
    m->down = false;
    m->open = true;
    m->open_ms = now_ms;
}

/* REQ-0036: a completed hold runs only this screen, and so does the press that closes it */
ip_input_t ip_screen_button(ip_screen_t *m, uint8_t id, bool pressed, uint64_t now_ms)
{
    const uint32_t bit = id < 32 ? 1u << id : 0;
    if (pressed) {
        m->dead_buttons &= ~bit;    /* left over from a release that got lost */
        if (m->open) {
            m->open = false;
            m->dead_buttons |= bit;
            return IP_INPUT_SWALLOW;
        }
        if (id != IP_SCREEN_BUTTON_ID) {
            return IP_INPUT_PASS;
        }
        m->down = true;
        m->press_ms = now_ms;
        return IP_INPUT_SWALLOW;
    }
    if (m->dead_buttons & bit) {
        m->dead_buttons &= ~bit;
        return IP_INPUT_SWALLOW;
    }
    if (id != IP_SCREEN_BUTTON_ID) {
        return IP_INPUT_PASS;
    }
    if (!m->down) {
        return IP_INPUT_SWALLOW;    /* its press was not seen, or belonged to the password reset */
    }
    if (now_ms - m->press_ms >= IP_SCREEN_HOLD_MS) {
        open_screen(m, now_ms);     /* released before the timer ran */
        return IP_INPUT_SWALLOW;
    }
    m->down = false;
    return IP_INPUT_CLICK;
}

ip_input_t ip_screen_touch(ip_screen_t *m, uint8_t touch_id, ip_touch_t phase, bool covered)
{
    uint32_t *dead = &m->dead_touches[touch_id / 32];
    const uint32_t bit = 1u << (touch_id % 32);
    if (phase == IP_TOUCH_START) {
        *dead &= ~bit;
        if (!m->open && !covered) {
            return IP_INPUT_PASS;
        }
        m->open = false;
        *dead |= bit;
        return IP_INPUT_SWALLOW;
    }
    const bool swallow = *dead & bit;
    if (phase == IP_TOUCH_END) {
        *dead &= ~bit;
    }
    return swallow ? IP_INPUT_SWALLOW : IP_INPUT_PASS;
}

ip_input_t ip_screen_rotate(const ip_screen_t *m)
{
    return m->open ? IP_INPUT_SWALLOW : IP_INPUT_PASS;
}

void ip_screen_taken(ip_screen_t *m, bool pressed)
{
    m->down = false;
    if (pressed) {
        m->open = false;
    }
}

void ip_screen_tick(ip_screen_t *m, uint64_t now_ms)
{
    if (m->down && now_ms - m->press_ms >= IP_SCREEN_HOLD_MS) {
        open_screen(m, now_ms);
        m->dead_buttons |= 1u << IP_SCREEN_BUTTON_ID;   /* still held: its release does nothing */
    } else if (m->open && now_ms - m->open_ms >= IP_SCREEN_SHOW_MS) {
        m->open = false;
    }
}

/* ------------------------------------------------------------------ content */

/* Part `part` of the host name split over HOST_CELLS keys: before "-" and "." where it fits, otherwise anywhere. */
static void host_part(const char *host, int part, char *out, size_t cap)
{
    const size_t len = strlen(host);
    for (size_t max = HOST_CHARS; ; max++) {
        size_t start[HOST_CELLS + 1] = { 0 };
        int n = 0;
        size_t pos = 0;
        while (pos < len && n < HOST_CELLS) {
            size_t end = len;
            if (len - pos > max) {
                end = pos + max;
                for (size_t i = end; i > pos && max <= HOST_BREAK_MAX; i--) {
                    if (host[i] == '-' || host[i] == '.') {
                        end = i;
                        break;
                    }
                }
            }
            start[n++] = pos;
            pos = end;
        }
        if (pos < len) {
            continue;       /* longer parts are needed (each key then wraps its text) */
        }
        const size_t from = part < n ? start[part] : len;
        const size_t to = part + 1 < n ? start[part + 1] : len;
        snprintf(out, cap, "%.*s", (int)(to - from), host + from);
        return;
    }
}

static uint32_t cell_sig(const ip_cell_t *c)
{
    uint32_t h = 2166136261u;
    const uint32_t words[] = { (uint32_t)(uintptr_t)c->bits, c->fg565, c->bg565, c->large };
    for (size_t i = 0; i < sizeof(words); i++) {
        h = (h ^ ((const uint8_t *)words)[i]) * 16777619u;
    }
    for (const char *p = c->text; *p; p++) {
        h = (h ^ (uint8_t)*p) * 16777619u;
    }
    return h;
}

/* REQ-0036: the address and the host name, or why there is none */
static void fill_cell(const ip_view_t *v, int row, int col, ip_cell_t *c)
{
    if (v->net == IP_NET_READY) {
        if (row == 0) {
            snprintf(c->text, sizeof(c->text), "%u%s", v->ip[col], col < 3 ? "." : "");
            c->large = true;
        } else if (row == 2 && col == 0) {
            c->bits = ip_msg_or[0];
        } else if (row == 2) {
            host_part(v->host, col - 1, c->text, sizeof(c->text));
        }
    } else if (row == 0) {
        if (v->net == IP_NET_NO_CABLE) {
            c->bits = ip_msg_no_cable[col];
            c->fg565 = BLACK;
            c->bg565 = ORANGE;
        } else if (v->net == IP_NET_FAILED) {
            c->bits = ip_msg_failed[col];
            c->bg565 = RED;
        } else {
            c->bits = ip_msg_acquiring[col];
        }
    }
}

bool ip_view_cell(const ip_view_t *v, int idx, int cols, int rows, ip_cell_t *out)
{
    memset(out, 0, sizeof(*out));
    if ((!v->open && !v->setup) || idx < 0 || cols < TEXT_COLS || rows < TEXT_ROWS) {
        return false;
    }
    if (v->setup) {
        cols = TEXT_COLS;   /* the setup code is on keys 4..7 whatever the grid is: count the keys the same way */
    }
    const int row = idx / cols, col = idx % cols;
    if (!v->open && (row == 1 || row >= TEXT_ROWS)) {
        return false;
    }
    out->fg565 = WHITE;
    out->bg565 = BLACK;
    if (row < TEXT_ROWS && col < TEXT_COLS) {
        fill_cell(v, row, col, out);
    }
    out->sig = cell_sig(out);
    return true;
}

void ip_cell_draw(const ip_cell_t *c, uint16_t *out)
{
    for (int i = 0; i < IP_CELL_SIZE * IP_CELL_SIZE; i++) {
        out[i] = c->bg565;
    }
    if (!c->bits) {
        return;
    }
    uint16_t *dst = out + (IP_CELL_SIZE - IP_MSG_H) / 2 * IP_CELL_SIZE + (IP_CELL_SIZE - IP_MSG_W) / 2;
    for (int y = 0; y < IP_MSG_H; y++) {
        for (int x = 0; x < IP_MSG_W; x++) {
            if (c->bits[y * IP_MSG_W / 8 + x / 8] & (0x80 >> (x % 8))) {
                dst[y * IP_CELL_SIZE + x] = c->fg565;
            }
        }
    }
}
