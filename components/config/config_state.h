/* What was last shown on the device: the active page and what the script drew over the configured keys (state.json). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "config.h"

typedef struct {
    bool has_label, has_bg;
    uint8_t r, g, b;
    char label[48];
} key_overlay_t;

#define STATE_KEY_COUNT (CONFIG_MAX_PAGES * (CONFIG_MAX_KEY_INDEX + 1))
#define STATE_KEY(p, k) ((p) * (CONFIG_MAX_KEY_INDEX + 1) + (k))

typedef struct {
    int page;
    uint32_t script;            /* fingerprint of the main.be that drew the overlays; 0 = none */
    int brightness;             /* -1: not changed by the script */
    bool btn_has[8];
    uint8_t btn_rgb[8][3];
    key_overlay_t *keys;        /* [STATE_KEY_COUNT], NULL: no key was changed */
} config_state_t;

/* malloc'd JSON text, NULL: out of memory */
char *config_state_print(const config_state_t *s);
/* Fill *s from such a text. Entries that make no sense are skipped. False: not a state file, *s is unchanged. */
bool config_state_parse(const char *text, config_state_t *s);
