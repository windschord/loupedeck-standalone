#pragma once
#include <stdint.h>
#include "esp_err.h"
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RENDER_KEY_PIXELS (90 * 90)

/**
 * Compose a 90x90 RGB565 little-endian key image into `out` (RENDER_KEY_PIXELS uint16_t):
 * background colour, then (optionally) the icon file CONFIG_ICON_DIR/<icon> (raw RGB565 LE 90x90)
 * covering the whole key. A missing icon file is not an error (background only).
 *
 * TODO (Phase 3): draw k->label with LVGL (lv_canvas / lv_draw_label). Intentionally not
 * implemented yet; do not add LVGL as a dependency before then.
 */
esp_err_t render_key(const config_key_t *k, uint16_t *out);

#ifdef __cplusplus
}
#endif
