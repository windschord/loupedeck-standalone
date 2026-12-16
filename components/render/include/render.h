#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RENDER_KEY_PIXELS (90 * 90)

/**
 * Compose a 90x90 RGB565 little-endian key image into `out` (RENDER_KEY_PIXELS uint16_t):
 * background colour, optional icon file CONFIG_ICON_DIR/<icon> (raw RGB565 LE 90x90, covers the
 * whole key), then the label text drawn with LVGL v9 (color/size/position from config_key_t).
 * A missing icon file is not an error (background only).
 *
 * LVGL renders off-screen (an lv_display with a 90x90 FULL-mode draw buffer; no display driver).
 * All LVGL use is serialised by one internal mutex, and it is initialised lazily on first call.
 * Call from a normal task with a >= 8KB stack (the UI task); never from the USB callback context.
 *
 * If CONFIG_FONT_PATH (/data/fonts/label.ttf) exists it is used through LVGL tiny_ttf (the whole file
 * is held in PSRAM), otherwise the built-in Montserrat 14/20/28 (ASCII only) is used.
 */
esp_err_t render_key(const config_key_t *k, uint16_t *out);

/** Create the internal mutex early (optional: it is otherwise created on the first render_key()). */
esp_err_t render_init(void);

/**
 * Parse the TTF file at `path` with the renderer's own parser to verify it is loadable (used by the font upload
 * before the file replaces label.ttf). ESP_OK = parsed. Not a security boundary: see README (untrusted TTF).
 */
esp_err_t render_font_probe(const char *path);

/** Signature of everything that influences the rendered image (key fields + render generation). */
uint32_t render_key_sig(const config_key_t *k);

/** Icons or the label font changed on flash: forget cached fonts and change every signature. */
void render_invalidate(void);

#ifdef __cplusplus
}
#endif
