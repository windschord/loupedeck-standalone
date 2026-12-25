#include "auth_screen.h"
#include <stdio.h>

static void put(auth_screen_t *s, auth_screen_kind_t kind, const char *a, const char *b, const char *c, const char *d)
{
    const char *const l[4] = { a, b, c, d };
    s->kind = kind;
    s->large = -1;
    for (int i = 0; i < 4; i++) {
        snprintf(s->label[i], sizeof(s->label[i]), "%s", l[i]);
    }
}

bool auth_screen(const auth_reset_view_t *v, auth_screen_t *out)
{
    char n[20];
    if (v->state == AUTH_RST_HOLDING) {
        snprintf(n, sizeof(n), "%u / %u s", (unsigned)(v->held_ms / 1000), (unsigned)(AUTH_RESET_HOLD_MS / 1000));
        put(out, AUTH_SCREEN_PROGRESS, "RESET PW", "KEEP HOLDING", n, "RELEASE=CANCEL");
    } else if (v->state == AUTH_RST_CONFIRM) {
        snprintf(n, sizeof(n), "%u s LEFT", (unsigned)((v->confirm_left_ms + 999) / 1000));
        put(out, AUTH_SCREEN_ALERT, "RESET PW?", "PRESS BTN 8", "TO CONFIRM", n);
    } else if (v->done_recent && v->result == AUTH_RESET_FAILED) {
        put(out, AUTH_SCREEN_ALERT, "RESET FAILED", "NOTHING CHANGED", "RESTART AND", "TRY AGAIN");
    } else if (v->done_recent && v->result == AUTH_RESET_NOT_SAVED) {
        put(out, AUTH_SCREEN_ALERT, "PASSWORD RESET", "NOT SAVED", "A RESTART", "UNDOES IT");
    } else if (v->setup_locked) {   /* too many wrong codes since boot: only the physical button reopens setup */
        put(out, AUTH_SCREEN_ALERT, "SETUP LOCKED", "PRESS ROUND", "BUTTON AT", "RIGHT END");
    } else if (v->done_recent) {
        put(out, AUTH_SCREEN_DONE, "PASSWORD", "CLEARED", "SET A NEW ONE", "IN THE WEB UI");
    } else if (v->setup_active) {   /* no password yet: the one-time owner-verification code */
        put(out, AUTH_SCREEN_SETUP, v->creds_lost ? "CREDENTIALS LOST" : v->reset_unsaved ? "RESET NOT SAVED" : "SETUP CODE",
            v->setup_code, "ENTER IT IN", "THE WEB UI");
        out->large = 1;
    } else {
        return false;
    }
    return true;
}
