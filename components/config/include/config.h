/*
 * Persistent configuration (LittleFS /data/config.json) + icon store.
 *
 * config.json schema:
 * {
 *   "brightness": 0..10,
 *   "haptic": { "enabled": true, "strength": "short|medium|long" },   (vibrate on press; default on; only "enabled": false disables)
 *   "active_page": 0,
 *   "mqtt": { "uri": "mqtt://host:1883" },
 *   "pages": [ {
 *     "name": "Home",
 *     "keys":    [ { "index": 0..11, "bg": "#RRGGBB", "icon": "name.rgb565", "label": "text", "label_color": "#RRGGBB", "label_size": "small|medium|large",
 *                 "label_pos": "top|center|bottom", "action": {..} } ],
 *     "knobs":   [ { "index": 1..6 (hw id: 1 TL,2 CL,3 BL,4 TR,5 CR,6 BR), "cw": {..}, "ccw": {..}, "press": {..},
 *                 side screen (60x90 next to the knob, all optional): "label": "text", "icon": "name.rgb565", "bg": "#RRGGBB",
 *                 "label_color": "#RRGGBB", "label_size": "small|medium|large", "label_pos": "top|center|bottom",
 *                 "bar": "none|horizontal|vertical",
 *                 "repeat": "step|once" (cw/ccw once per detent step [default, max 10 per event] or once per event),
 *                 "dial": {"type":"service_dial","service":"spotify","modes":[{"mode":"volume"},..]} (index 1..6; service dial: press
 *                 cycles modes, rotation acts in the current mode, replaces cw/ccw/press; see docs/SERVICES.md) } ],
 *     "button_color": "#RRGGBB",   (optional: LED colour of this page's round button, default: palette by page index)
 *     "buttons": [ { "index": 0..7, "color": "#RRGGBB", "action": {..} } ]   (legacy: accepted, but IGNORED)
 *   } ]
 * The 8 round buttons are page selectors: button i switches to page i (see config_page_button_leds()).
 * }
 * An {..} action is an object with a "type" string, validated through the registered validator.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_event.h"
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CONFIG_MOUNT_POINT   "/data"
#define CONFIG_FILE_PATH     CONFIG_MOUNT_POINT "/config.json"
#define CONFIG_ICON_DIR      CONFIG_MOUNT_POINT "/icons"
#define CONFIG_FONT_DIR      CONFIG_MOUNT_POINT "/fonts"
#define CONFIG_FONT_PATH     CONFIG_FONT_DIR "/label.ttf"
#define CONFIG_FONT_MAX_BYTES (3 * 1024 * 1024)
#define CONFIG_MAX_BYTES     (32 * 1024)
#define CONFIG_MAX_PAGES     16
#define CONFIG_BUTTON_COUNT  8    /* round buttons under the screen = page selectors */
#define CONFIG_MAX_KEY_INDEX 14   /* Live S has 15 keys; Live uses 0..11 */
#define CONFIG_ICON_BYTES    (90 * 90 * 2)
#define CONFIG_SIDE_ICON_BYTES (60 * 90 * 2)  /* icon for a side screen: raw RGB565 LE 60x90 (same icon dir / name rule) */
#define CONFIG_JSON_MAX_DEPTH 16  /* nesting limit enforced before every cJSON_Parse of a request/file (stack safety) */
#define CONFIG_BAD_PATH      CONFIG_FILE_PATH ".bad"  /* last invalid config.json, kept when defaults replace it */

ESP_EVENT_DECLARE_BASE(CONFIG_EVENT);
typedef enum {
    CONFIG_EVT_RELOADED = 0,    /* whole config replaced (also posted once after init) */
    CONFIG_EVT_PAGE_CHANGED,    /* data: int active page index (data == NULL: just redraw, e.g. icons changed) */
    CONFIG_EVT_OVERLAY_CHANGED, /* a runtime overlay (script) changed: redraw changed keys */
    CONFIG_EVT_OVERLAY_CLEARED, /* every overlay was dropped (script reload): redraw, and let the dial runtime restore its side screens */
} config_event_id_t;

typedef enum { CONFIG_LABEL_SMALL = 0, CONFIG_LABEL_MEDIUM, CONFIG_LABEL_LARGE } config_label_size_t;
typedef enum { CONFIG_LABEL_TOP = 0, CONFIG_LABEL_CENTER, CONFIG_LABEL_BOTTOM } config_label_pos_t;

typedef struct {
    bool present;
    uint16_t bg565;
    char icon[48];
    char label[48];             /* UTF-8, <= 47 bytes */
    uint8_t label_r, label_g, label_b;  /* default white */
    uint8_t label_size;         /* config_label_size_t, default medium */
    uint8_t label_pos;          /* config_label_pos_t, default center */
    /* RAM image drawn instead of `icon` (PC agent overlay, docs/PC_AGENT_PROTOCOL.md section 10): RGB565 LE, 90x90 for a key.
     * NULL = none. Only valid for the duration of the render call; image_gen changes whenever the pixels do (signature). */
    const uint16_t *image565;
    uint32_t image_gen;
} config_key_t;

typedef enum { CONFIG_BAR_NONE = 0, CONFIG_BAR_HORIZONTAL, CONFIG_BAR_VERTICAL } config_bar_t;

/** What one side screen (60x90 next to a knob) shows: configuration merged with the runtime overlay (script). */
typedef struct {
    bool present;               /* anything configured/overlaid; false = blank black slot */
    uint16_t bg565;
    char icon[48];
    char label[48];             /* UTF-8, <= 47 bytes */
    uint8_t label_r, label_g, label_b;  /* default white */
    uint8_t label_size;         /* config_label_size_t, default small (60px wide) */
    uint8_t label_pos;          /* config_label_pos_t, default center (top while a value is shown) */
    uint8_t bar;                /* config_bar_t, default horizontal (only drawn while has_value) */
    bool has_value;             /* a value was set at runtime (overlay) */
    double value, vmin, vmax;
    const uint16_t *image565;   /* RAM image (PC agent overlay), RGB565 LE 60x90; see config_key_t */
    uint32_t image_gen;
} config_knob_disp_t;

typedef enum { CONFIG_KNOB_CW = 0, CONFIG_KNOB_CCW, CONFIG_KNOB_PRESS } config_knob_act_t;

/** Validator for the "action" objects; installed by main so config does not depend on actions. */
typedef esp_err_t (*config_action_validator_t)(const cJSON *action, char *err, size_t err_len);
void config_set_action_validator(config_action_validator_t fn);

/** State of the flash storage, exposed via GET /api/state. */
typedef struct {
    bool mounted;             /* LittleFS is mounted; false = running on in-RAM defaults, nothing is persisted */
    bool blank_formatted;     /* the partition was blank (first boot) and has been formatted */
    bool config_recovered;    /* config.json was invalid: defaults were installed */
    bool bad_saved;           /* ... and the invalid file was kept as config.json.bad */
    char note[96];            /* last problem, human readable ("" if none) */
} config_storage_info_t;

/**
 * Mount LittleFS, create icon dir, load (or create default) config. Posts CONFIG_EVT_RELOADED.
 * The partition is NEVER formatted implicitly unless it is completely blank (virgin flash): a failed mount
 * is retried once and then the device runs with the defaults in RAM (see config_storage_info()); use
 * config_storage_format() (POST /api/storage/format) to wipe it explicitly. An invalid config.json is
 * renamed to config.json.bad before the defaults are written. Returns ESP_OK also in the degraded mode.
 */
esp_err_t config_init(void);
/** Snapshot of the storage state. */
void config_storage_info(config_storage_info_t *out);
/** Erase the whole LittleFS partition (config, icons, fonts, scripts), re-mount and install the default config.
 *  *erased (optional) is true once the erase itself succeeded, even when the following re-mount / default config fails (the
 *  call then returns that error): the caller must treat everything stored on LittleFS (e.g. the PC pairing) as gone. It stays
 *  false when the erase failed. */
esp_err_t config_storage_format(bool *erased);

/** Validate a parsed config document. err receives a human readable reason. */
esp_err_t config_validate(const cJSON *root, char *err, size_t err_len);
/**
 * cJSON_Parse() guarded against deep nesting: documents nested deeper than CONFIG_JSON_MAX_DEPTH are rejected
 * before parsing (cJSON recurses; the httpd task stack is only 10KB). err (optional) gets the reason.
 */
cJSON *config_json_parse_limited(const char *text, char *err, size_t err_len);
/** Iterative, string/escape aware nesting check: false if brackets nest deeper than max_depth. */
bool config_json_depth_ok(const char *s, size_t len, int max_depth);
/** Parse + validate + atomically save + swap in + post CONFIG_EVT_RELOADED. */
esp_err_t config_set_from_text(const char *text, char *err, size_t err_len);
/** Replace the config with the firmware default (the one a blank flash gets; CONFIG_LDP_TEST_DEFAULTS selects the test one).
 *  Persisted like config_set_from_text(): a failed save returns the error (err = reason) and keeps the current config.
 *  Icons, scripts, the font and the credentials are NOT touched. */
esp_err_t config_reset_to_default(char *err, size_t err_len);
/** Serialise the current config. Caller frees with free(). */
char *config_to_text(void);

int config_page_count(void);
int config_active_page(void);
esp_err_t config_set_active_page(int idx);
esp_err_t config_set_active_page_by_name(const char *name);
int config_brightness(void);
/** Vibration pattern for a physical press (ld_vibrate() argument: short 1, medium 10, long 15), or 0 only when "haptic" has
 *  "enabled": false (unset = on). Reads the live config, so a saved change applies to the very next press. */
int config_haptic_pattern(void);
/** Copy MQTT uri (empty string if unset). */
void config_mqtt_uri(char *out, size_t len);

/** Lookups use the *active* page when page < 0. */
bool config_get_key(int page, int key_index, config_key_t *out);
/** Deep copies (caller cJSON_Delete()s). NULL if nothing configured. */
cJSON *config_dup_key_action(int page, int key_index);
cJSON *config_dup_knob_action(int page, int knob_id, config_knob_act_t which);
/** The 8 round-button LED colours for the current state (page colours, active page, script overlays). */
void config_get_button_leds(uint8_t out[CONFIG_BUTTON_COUNT][3]);

/* ---- page buttons: pure mapping (config_validate.c, host tested) ---- */
#define CONFIG_BUTTON_DIM_PERCENT 25   /* inactive page buttons: each channel scaled to this ... */
#define CONFIG_BUTTON_DIM_MIN 16       /* ... but a non-zero channel keeps at least min(value, this) */
typedef struct {
    bool has;
    uint8_t r, g, b;
} config_rgb_opt_t;
/** Default button colour of page index 0..7 (palette: white, red, green, blue, yellow, purple, cyan, orange). */
bool config_default_button_color(int page_index, uint8_t *r, uint8_t *g, uint8_t *b);
/** Dim a colour for an inactive page button. */
void config_button_dim(uint8_t *r, uint8_t *g, uint8_t *b);
/**
 * Button i selects page i. Button i is off when i >= page_count (pages beyond 8 are not reachable), otherwise it shows
 * page_color[i] (has == false: the default palette colour), at full brightness for the active page and dimmed for the
 * others. overlay[i].has (script ld.button_color) replaces the result, also for a button without a page.
 * page_color / overlay may be NULL (= nothing set).
 */
void config_page_button_leds(int page_count, int active_page, const config_rgb_opt_t page_color[CONFIG_BUTTON_COUNT],
                             const config_rgb_opt_t overlay[CONFIG_BUTTON_COUNT], uint8_t out[CONFIG_BUTTON_COUNT][3]);

/*
 * Runtime overlays (used by the script engine). They sit ON TOP of the loaded config, are never written to
 * flash and are dropped on reboot / config_overlay_clear(). config_get_key(), config_get_button_leds() and
 * config_brightness() return the overlaid values, so the normal render signature path picks changes up.
 * Key overlays are per page index (page < 0 = active page); button colours and brightness are global.
 * A config save (PUT /api/config) keeps the overlays.
 */
esp_err_t config_overlay_key_label(int page, int key_index, const char *label);
esp_err_t config_overlay_key_bg(int page, int key_index, uint8_t r, uint8_t g, uint8_t b);
esp_err_t config_overlay_button_color(int button_index, uint8_t r, uint8_t g, uint8_t b);
esp_err_t config_overlay_brightness(int level);   /* 0..10 */
/** Side-screen overlay of knob `knob_id` (1..6), per page like key overlays (page < 0 = active page). NULL members and
 *  unset flags leave that property alone; icon "" removes an overlaid icon. Fails (ESP_ERR_INVALID_ARG) for a bad
 *  knob/page, label > 47 bytes or an invalid icon name. */
typedef struct {
    const char *label;          /* NULL: unchanged */
    const char *icon;           /* NULL: unchanged, "": none */
    bool has_fg, has_bg;
    uint8_t fg[3], bg[3];
} config_knob_label_ov_t;
esp_err_t config_overlay_knob_label(int page, int knob_id, const config_knob_label_ov_t *ov);
/** Value shown on the side screen (number + bar within [vmin, vmax]). Fails for NaN value or !(vmax > vmin). */
esp_err_t config_overlay_knob_value(int page, int knob_id, double value, double vmin, double vmax);
/** Drop every overlay. The redraw request can fail (see config_request_redraw()): the overlays are gone anyway. */
esp_err_t config_overlay_clear(void);
/** Post only CONFIG_EVT_OVERLAY_CLEARED (never clears anything): for retrying after config_overlay_clear() cleared the overlays
 *  but could not post the event (queue full). */
esp_err_t config_overlay_notify_cleared(void);
/** Counter incremented with every config replacement (before the new config is visible to readers). Lets a consumer detect that
 *  state derived from the config is stale even when the reload event was lost. */
uint32_t config_generation(void);
/** Ask the UI task to redraw keys whose signature changed (no force). Non-blocking: ESP_ERR_TIMEOUT when the event
 *  queue is full -- the caller must keep its "needs redraw" state and ask again. */
esp_err_t config_request_redraw(void);
/** Side screen of knob `knob_id` (1..6) on `page` (< 0: active): configured fields + overlay. Returns .present. */
bool config_get_knob_display(int page, int knob_id, config_knob_disp_t *out);
/** Copy the name of page idx; false if out of range. */
bool config_page_name(int idx, char *out, size_t len);
/** Active page index and its name from ONE consistent snapshot of the config (the lock is held for both), so a config
 *  replacement between two separate calls cannot pair an index with another page's name. Returns the index. */
int config_active_page_info(char *name, size_t len);

/* helpers */
bool config_parse_color(const char *s, uint8_t *r, uint8_t *g, uint8_t *b);
static inline uint16_t config_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
}
bool config_label_size_parse(const char *s, uint8_t *out);
bool config_label_pos_parse(const char *s, uint8_t *out);
bool config_bar_parse(const char *s, uint8_t *out);

/** Knob "repeat": "step" (default; cw/ccw run once per detent step of one event) or "once" (once per event). */
#define CONFIG_KNOB_REPEAT_MAX 10
bool config_repeat_parse(const char *s, bool *once);
/** How many times to run cw/ccw for one knob event of `delta` steps: 0 for 0, 1 if `once`, else |delta| capped at CONFIG_KNOB_REPEAT_MAX. */
int config_knob_repeat_count(int delta, bool once);
/** Repeat count and the action copies for one knob event, all from ONE config snapshot (one lock): fills acts[0..n-1]
 *  with deep copies of the knob's cw/ccw/press action (entries may be NULL if unconfigured; caller cJSON_Delete()s) and
 *  returns n = config_knob_repeat_count(delta, repeat=="once") capped at `max` (page < 0: active page). */
int config_dup_knob_turn(int page, int knob_id, int delta, config_knob_act_t which, cJSON **acts, int max);
/** The knob's configured "repeat" is "once" (page < 0: active page). */
bool config_knob_repeat_once(int page, int knob_id);
/** The knob has a "dial" on `page` (< 0: the active page); *page_out receives that page's index. */
bool config_knob_has_dial(int page, int knob_id, int *page_out);
/** Deep copy of the knob's "dial" object (caller cJSON_Delete()s); NULL if none. */
cJSON *config_dup_knob_dial(int page, int knob_id);
/** Side screen overlay of a dial in ONE step (replaces label + value overlays; page < 0: active). label <= 47 bytes. */
esp_err_t config_overlay_knob_show(int page, int knob_id, const char *label, bool has_value, double value, double vmin, double vmax);
/** Drop the overlay of one side screen. */
esp_err_t config_overlay_knob_reset(int page, int knob_id);
/** Icon file name rule: [A-Za-z0-9_-]{1,32}.rgb565 */
bool config_icon_name_valid(const char *name);

#ifdef __cplusplus
}
#endif
