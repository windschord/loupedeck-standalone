/*
 * IP address screen on the Loupedeck keys (REQ-0036), pure logic, tested on the host: which input opens and closes it, and what
 * every key shows. ip_screen_ui.h connects it to the timers and the network state.
 *
 *   open:  hold the leftmost round button for IP_SCREEN_HOLD_MS. That button therefore does its normal work (page switch, script
 *          hook) only when it is released before that: a completed hold runs nothing but this screen.
 *   close: any press of a key, button or dial (which then does nothing else), or IP_SCREEN_SHOW_MS. Turning a dial does nothing.
 *   setup: while no password is set, the rows above and below the setup code show the address without any input.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IP_SCREEN_BUTTON_ID 0x07    /* LD_ID_BUTTON_FIRST: the leftmost of the eight round buttons */
#define IP_SCREEN_HOLD_MS   3000u
#define IP_SCREEN_SHOW_MS   30000u

/* ---- input ---- */

typedef struct {
    bool down;                  /* the button is held and has done nothing yet */
    bool open;
    uint64_t press_ms;
    uint64_t open_ms;
    uint32_t dead_buttons;      /* bit per hardware id: the press was swallowed, so its release is too */
    uint32_t dead_touches[8];   /* the same per touch id */
} ip_screen_t;

typedef enum {
    IP_INPUT_PASS = 0,          /* handle it as usual */
    IP_INPUT_SWALLOW,           /* do nothing */
    IP_INPUT_CLICK,             /* the release of a short press: handle the press and the release now */
} ip_input_t;

typedef enum { IP_TOUCH_START = 0, IP_TOUCH_MOVE, IP_TOUCH_END } ip_touch_t;

/** Loupedeck connected or disconnected: whatever was held or shown is gone. */
void ip_screen_reset(ip_screen_t *m);
/** Button or dial press / release by its hardware id. */
ip_input_t ip_screen_button(ip_screen_t *m, uint8_t id, bool pressed, uint64_t now_ms);
/** covered: the touched key is hidden by the setup rows. */
ip_input_t ip_screen_touch(ip_screen_t *m, uint8_t touch_id, ip_touch_t phase, bool covered);
ip_input_t ip_screen_rotate(const ip_screen_t *m);
/** The password reset (components/auth) took a button event: it ends the hold, and a press closes the screen. */
void ip_screen_taken(ip_screen_t *m, bool pressed);
/** Opens after the hold, closes after the time is up. */
void ip_screen_tick(ip_screen_t *m, uint64_t now_ms);

/* ---- content ---- */

typedef enum {
    IP_NET_ACQUIRING = 0,
    IP_NET_NO_CABLE,
    IP_NET_FAILED,              /* the Ethernet driver did not start */
    IP_NET_READY,
} ip_net_t;

typedef struct {
    bool open;                  /* the whole screen */
    bool setup;                 /* no password yet: only the rows around the setup code (keys 4..7) */
    ip_net_t net;
    uint8_t ip[4];              /* IP_NET_READY */
    char host[72];              /* "loupedeck-standalone.local" */
} ip_view_t;

#define IP_CELL_SIZE 90

typedef struct {
    char text[32];              /* ASCII, drawn with the label font; "" = none */
    bool large;
    const uint8_t *bits;        /* or a Japanese text as a bitmap (the built-in font has no such glyphs); NULL = none */
    uint16_t fg565, bg565;
    uint32_t sig;               /* changes with the content */
} ip_cell_t;

/** What key idx shows (a cell without text and bits is black). false: the key is not covered, draw it as configured. */
bool ip_view_cell(const ip_view_t *v, int idx, int cols, int rows, ip_cell_t *out);
/** IP_CELL_SIZE x IP_CELL_SIZE RGB565 image of a cell with bits. */
void ip_cell_draw(const ip_cell_t *c, uint16_t *out);

#ifdef __cplusplus
}
#endif
