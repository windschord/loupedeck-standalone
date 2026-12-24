/*
 * Pure (cJSON/libc only) helpers behind the runtime overlays and the side-screen merge. They live in config_validate.c so
 * the host tests (components/config/test) cover the real logic; config.c only adds the lock and the storage.
 */
#pragma once
#include <stdbool.h>
#include "config.h"

#define CONFIG_KNOB_SLOTS 6

/* Runtime overlay of one side screen (per page and knob id 1..6); guarded by config.c's lock. */
typedef struct {
    bool has_label, has_icon, has_fg, has_bg, has_value;
    uint8_t fg[3], bg[3];
    char label[48], icon[48];
    double value, vmin, vmax;
} knob_overlay_t;

/* Runtime overlay of one key; guarded by config.c's lock. */
typedef struct {
    bool has_label, has_bg, has_state;
    uint8_t r, g, b;
    uint8_t state;              /* config_key_state_t */
    char state_text[16];
    char label[48];
} key_overlay_t;

/** The configured fields of the "keys" entry `k` (NULL: out->present = false), then the overlay on top (ov may be NULL). */
void config_key_from_json(const cJSON *k, config_key_t *out);
void config_key_apply_overlay(const key_overlay_t *ov, config_key_t *out);

/** Value overlay arguments: not NaN, vmax > vmin, span <= 1e300 (so (value - vmin) / (vmax - vmin) cannot overflow). */
bool config_knob_value_valid(double value, double vmin, double vmax);
/** Label overlay arguments: ov non-NULL, label <= 47 bytes, icon "" or a valid icon file name. */
bool config_knob_label_valid(const config_knob_label_ov_t *ov);
/** Knob id 1..6. */
bool config_knob_id_valid(int knob_id);
/** Page index usable for an overlay: 0 <= page < CONFIG_MAX_PAGES. */
bool config_overlay_page_valid(int page);

/** Store arguments (already validated) into the overlay: NULL / unset members leave the property alone. */
void config_knob_overlay_set_label(knob_overlay_t *o, const config_knob_label_ov_t *ov);
void config_knob_overlay_set_value(knob_overlay_t *o, double value, double vmin, double vmax);

/** Replace the whole overlay by a label (<= 47 bytes, "" = none) and optionally a value (callers validated both). */
void config_knob_overlay_show(knob_overlay_t *o, const char *label, bool has_value, double value, double vmin, double vmax);

/** Defaults for a side screen (white small label, centred, horizontal bar), then the configured fields of the "knobs"
 *  entry `k` (may be NULL); sets out->present when the entry has any display field. */
void config_knob_disp_init(config_knob_disp_t *out);
void config_knob_from_json(const cJSON *k, config_knob_disp_t *out);
/** Merge the overlay on top (ov may be NULL): sets present when the overlay has anything. */
void config_knob_apply_overlay(const knob_overlay_t *ov, config_knob_disp_t *out);
