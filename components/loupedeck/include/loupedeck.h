/*
 * Loupedeck Live driver (USB host, CDC-ACM serial + pseudo-WebSocket framing).
 *
 * Threading: ld_* calls may be made from any task (not from ISR / the USB RX
 * callback). They block while the USB bulk write is in progress; they are
 * serialised by an internal mutex. The RX callback never blocks: it only
 * posts events to the default esp_event loop with a zero timeout.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "esp_event.h"
#include "ld_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

ESP_EVENT_DECLARE_BASE(LD_EVENT);

typedef enum {
    LD_EVT_CONNECTED = 0,   /* data: ld_info_t */
    LD_EVT_DISCONNECTED,    /* data: none */
    LD_EVT_BUTTON,          /* data: ld_button_evt_t */
    LD_EVT_KNOB,            /* data: ld_knob_evt_t */
    LD_EVT_TOUCH,           /* data: ld_touch_evt_t */
} ld_event_id_t;

/*
 * Hardware IDs (upstream constants.js BUTTONS):
 *   0x00 knob CT (CT only), 0x01 TL, 0x02 CL, 0x03 BL, 0x04 TR, 0x05 CR, 0x06 BR
 *   0x07..0x0e = round buttons 0..7
 * Knob *presses* arrive as LD_EVT_BUTTON with id 0x01..0x06; rotation as LD_EVT_KNOB.
 */
#define LD_ID_KNOB_FIRST   0x01
#define LD_ID_KNOB_LAST    0x06
#define LD_ID_BUTTON_FIRST 0x07
#define LD_ID_BUTTON_LAST  0x0e
#define LD_NUM_BUTTONS     8

typedef struct {
    uint8_t id;      /* hardware id */
    bool pressed;
    bool remote;     /* from the REST API, not from the device: must not reach the physical password reset */
} ld_button_evt_t;

typedef struct {
    uint8_t id;      /* hardware id 0x01..0x06 */
    int8_t delta;    /* >0 clockwise */
} ld_knob_evt_t;

typedef enum { LD_TOUCH_START = 0, LD_TOUCH_MOVE, LD_TOUCH_END } ld_touch_phase_t;
typedef enum { LD_SCREEN_NONE = 0, LD_SCREEN_LEFT, LD_SCREEN_CENTER, LD_SCREEN_RIGHT } ld_screen_t;

typedef struct {
    uint8_t phase;     /* ld_touch_phase_t */
    uint8_t touch_id;
    uint8_t screen;    /* ld_screen_t */
    int8_t key;        /* key index, -1 if not on the key grid */
    uint16_t x, y;     /* absolute screen coordinates */
    bool remote;       /* from the REST API, not from the device: no vibration */
} ld_touch_evt_t;

typedef struct {
    char model[24];
    char serial[40];
    char version[16];
    uint8_t key_cols, key_rows;
    uint16_t width, height;
} ld_info_t;

/** Install USB host + CDC-ACM host and start the connect/reconnect task. */
esp_err_t ld_init(void);
bool ld_is_connected(void);
/** Copy device info (valid when connected). */
esp_err_t ld_get_info(ld_info_t *out);

/** level 0..10 (upstream MAX_BRIGHTNESS = 10) */
esp_err_t ld_set_brightness(uint8_t level);
/** button_index 0..7 (the 8 round buttons under the display) */
esp_err_t ld_set_button_color(uint8_t button_index, uint8_t r, uint8_t g, uint8_t b);
/** pattern: upstream HAPTIC values, e.g. 0x01 short, 0x0a medium, 0x0f long */
esp_err_t ld_vibrate(uint8_t pattern);

/**
 * Write RGB565 little-endian pixels (w*h*2 bytes, row-major) at ABSOLUTE screen
 * coordinates (screen is 480x270; left strip x 0..59, keys x 60..419, right strip 420..479)
 * and refresh the display.
 */
esp_err_t ld_draw_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *rgb565);
/** Same, but optionally skip the refresh so several rects can be batched; call ld_refresh() afterwards. */
esp_err_t ld_draw_rect_ex(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *rgb565, bool refresh);
esp_err_t ld_refresh(void);

#define LD_KEY_SIZE 90
/** Draw a 90x90 RGB565 LE buffer onto key `index` (row-major, 0..11 on Live) and refresh. */
esp_err_t ld_draw_key(uint8_t index, const uint16_t *rgb565_90x90);
esp_err_t ld_draw_key_ex(uint8_t index, const uint16_t *rgb565_90x90, bool refresh);

/** true if the connected device has the left/right 60px side screens (Live, Razer Stream Controller; not Live S). */
bool ld_has_side_screens(void);
/**
 * Draw a 60x90 RGB565 LE buffer (LD_SIDE_PIXELS, row-major) onto the side screen next to knob `knob_id` (hw id 1..6:
 * 1 TL, 2 CL, 3 BL = left column top to bottom, 4 TR, 5 CR, 6 BR = right column) and optionally refresh.
 * ESP_ERR_INVALID_ARG for another id or a device without side screens, ESP_ERR_INVALID_STATE when not connected.
 */
esp_err_t ld_draw_side_ex(uint8_t knob_id, const uint16_t *rgb565_60x90, bool refresh);
/** A part of a key / side screen: w x h pixels at x, y of it (inside it). Without refresh: call ld_refresh() afterwards. */
esp_err_t ld_draw_key_part(uint8_t index, uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *rgb565);
esp_err_t ld_draw_side_part(uint8_t knob_id, uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *rgb565);
esp_err_t ld_draw_side(uint8_t knob_id, const uint16_t *rgb565_60x90);

#ifdef __cplusplus
}
#endif
