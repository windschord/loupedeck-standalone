/*
 * What the four keys of the middle row show about the password: the progress and result of the physical reset, or the one-time
 * setup code while no password is set (docs/AUTH.md). Pure; ASCII only (the on-device font has no Japanese glyphs).
 */
#pragma once
#include <stdbool.h>
#include "auth_service.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { AUTH_SCREEN_PROGRESS, AUTH_SCREEN_ALERT, AUTH_SCREEN_SETUP, AUTH_SCREEN_DONE } auth_screen_kind_t;
typedef struct {
    auth_screen_kind_t kind;    /* background colour */
    char label[4][20];          /* left to right */
    int large;                  /* index of the label in the medium size, -1: none */
} auth_screen_t;

/** False: nothing to show. */
bool auth_screen(const auth_reset_view_t *v, auth_screen_t *out);

#ifdef __cplusplus
}
#endif
