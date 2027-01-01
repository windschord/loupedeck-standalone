/*
 * Persistent configuration (config.json on the SD card, see storage.h) + icon store.
 *
 * config.json schema:
 * {
 *   "brightness": 0..10,
 *   "history": 0..100,          how many previous versions of this file are kept (default 10)
 *   "haptic": { "enabled": true, "strength": "short|medium|long" },   (vibrate on press; default on; only "enabled": false disables)
 *   "active_page": 0,
 *   "saved_at": 1766366000,     set by the firmware: when these settings were saved (unix seconds); missing = unknown
 *   "mqtt": { "uri": "mqtt://host:1883" },
 *   "pages": [ {
 *     "name": "Home",
 *     "keys":    [ { "index": 0..14 (Live uses 0..11), "bg": "#RRGGBB", "icon": "name.rgb565", "label": "text", "label_color": "#RRGGBB", "label_size": "small|medium|large",
 *                 "label_pos": "top|center|bottom", "action": {..},
 *                 "icon" may also be "builtin:<name>", an icon of the firmware (components/render/icons), drawn in "icon_color" (default:
 *                 label_color) with the label in one small line below; "toggle": true = the key switches something on and off and shows
 *                 whether it is on (see config_key_state_t) } ],
 *     "knobs":   [ { "index": 1..6 (hw id: 1 TL,2 CL,3 BL,4 TR,5 CR,6 BR), "cw": {..}, "ccw": {..}, "press": {..},
 *                 side screen (60x90 next to the knob, all optional): "label": "text", "icon": "name.rgb565" or "builtin:<name>",
 *                 "icon_color": "#RRGGBB" (built-in icon and value bar; default: label_color), "bg": "#RRGGBB",
 *                 "label_color": "#RRGGBB", "label_size": "small|medium|large", "label_pos": "top|center|bottom",
 *                 "bar": "none|horizontal|vertical",
 *                 "repeat": "step|once" (cw/ccw once per detent step [default, max 10 per event] or once per event),
 *                 "dial": {"type":"service_dial","service":"spotify","modes":[{"mode":"volume"},..]} (index 1..6; service dial: replaces
 *                 cw/ccw, and with more than one mode also press; see docs/SERVICES.md) } ],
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
#include <time.h>
#include "esp_err.h"
#include "esp_event.h"
#include "cJSON.h"
#include "storage.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CONFIG_FILE_PATH     STORAGE_DATA_DIR "/config.json"
#define CONFIG_ICON_DIR      STORAGE_DATA_DIR "/icons"
#define CONFIG_FONT_DIR      STORAGE_DATA_DIR "/fonts"
#define CONFIG_SCRIPT_DIR    STORAGE_DATA_DIR "/scripts"
#define CONFIG_FONT_PATH     CONFIG_FONT_DIR "/label.ttf"
#define CONFIG_FONT_UPLOAD_PATH CONFIG_FONT_DIR "/upload.ttf"  /* not checked yet */
#define CONFIG_FONT_MAX_BYTES (3 * 1024 * 1024)
#define CONFIG_MAX_BYTES     (32 * 1024)          /* without the members that the firmware sets itself: "format", "saved_at", "history" */
#define CONFIG_MAX_FILE_BYTES (CONFIG_MAX_BYTES + 128) /* with them: a config.json, a version or the body of a request */
#define CONFIG_MAX_PAGES     16
#define CONFIG_KNOB_SLOTS    6           /* knobs with a side screen: ids 1..6 */
#define CONFIG_BUTTON_COUNT  8    /* round buttons under the screen = page selectors */
#define CONFIG_MAX_KEY_INDEX 14   /* Live S has 15 keys; Live uses 0..11 */
#define CONFIG_ICON_BYTES    (90 * 90 * 2)
#define CONFIG_SIDE_ICON_BYTES (60 * 90 * 2)  /* icon for a side screen: raw RGB565 LE 60x90 (same icon dir / name rule) */
#define CONFIG_JSON_MAX_DEPTH 16  /* nesting limit enforced before every cJSON_Parse of a request/file (stack safety) */
#define CONFIG_HISTORY_DIR   STORAGE_DATA_DIR "/history"
#define CONFIG_HISTORY_DEFAULT 10
#define CONFIG_HISTORY_MAX   100
#define CONFIG_BAD_PATH      CONFIG_FILE_PATH ".bad"  /* copy of the last invalid config.json */

ESP_EVENT_DECLARE_BASE(CONFIG_EVENT);
typedef enum {
    CONFIG_EVT_RELOADED = 0,    /* whole config replaced (also posted once after init) */
    CONFIG_EVT_PAGE_CHANGED,    /* data: int active page index (data == NULL: just redraw, e.g. icons changed) */
    CONFIG_EVT_OVERLAY_CHANGED, /* a runtime overlay (script) changed: redraw changed keys */
    CONFIG_EVT_OVERLAY_CLEARED, /* every overlay was dropped (script reload): redraw, and let the dial runtime restore its side screens */
} config_event_id_t;

typedef enum { CONFIG_LABEL_SMALL = 0, CONFIG_LABEL_MEDIUM, CONFIG_LABEL_LARGE } config_label_size_t;
typedef enum { CONFIG_LABEL_TOP = 0, CONFIG_LABEL_CENTER, CONFIG_LABEL_BOTTOM } config_label_pos_t;

/** What an on/off key shows. UNKNOWN: nobody has told the state yet (or the source is gone), shown as neither on nor off. */
typedef enum { CONFIG_STATE_NONE = 0 /* not an on/off key */, CONFIG_STATE_UNKNOWN, CONFIG_STATE_OFF, CONFIG_STATE_ON } config_key_state_t;

typedef struct {
    bool present;
    uint16_t bg565;
    char icon[48];
    char label[48];             /* UTF-8, <= 47 bytes */
    uint8_t label_r, label_g, label_b;  /* default white */
    uint8_t label_size;         /* config_label_size_t, default medium */
    uint8_t label_pos;          /* config_label_pos_t, default center */
    uint8_t icon_r, icon_g, icon_b;     /* built-in icon; default: label colour */
    uint8_t state;              /* config_key_state_t */
    char state_text[16];        /* up to 2 ASCII characters stand in the place of the dot; longer = not shown */
    bool dimmed;                /* in grey, a picture darker: the key cannot do anything at the moment */
    bool notice;                /* the label is not a name but what the device itself has to say: as small as it takes to be whole */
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
    uint8_t icon_r, icon_g, icon_b;     /* built-in icon and bar beside it; default: label colour */
    bool dimmed;                /* in grey: turning the knob does nothing at the moment */
    bool notice;                /* the text tells why (see config_key_t) */
    char base_label[48];        /* the configured label, for a service dial that shows a symbol or a value instead of a text */
    uint8_t label_size;         /* config_label_size_t, default small (60px wide) */
    uint8_t label_pos;          /* config_label_pos_t, default center (top while a value is shown) */
    uint8_t bar;                /* config_bar_t, default horizontal (only drawn while has_value) */
    bool has_value;             /* a value was set at runtime (overlay) */
    double value, vmin, vmax;
    const uint16_t *image565;   /* RAM image (PC agent overlay), RGB565 LE 60x90; see config_key_t */
    uint32_t image_gen;
    /* a service dial: filled just before drawing (main.c) */
    bool choosing;              /* a candidate that a press of the knob chooses */
    bool art;                   /* picture above the text; art565 NULL = not there (yet) */
    bool name;                  /* the text of the service is a name (REQ-0056) */
    bool art_tag;               /* the symbol of the label stands before the text */
    const uint16_t *art565;     /* RENDER_SIDE_ART square, RGB565 LE; valid during the render call */
    uint32_t art_gen;           /* changes whenever the picture does */
    uint8_t row;                /* place of the side screen: 0 top, 1 middle, 2 bottom */
    const char *run;            /* the whole text of a service: it moves when it does not fit; NULL = the label, at rest. Valid during the render call */
} config_knob_disp_t;

typedef enum { CONFIG_KNOB_CW = 0, CONFIG_KNOB_CCW, CONFIG_KNOB_PRESS } config_knob_act_t;

/** Validator for the "action" objects; installed by main so config does not depend on actions. */
typedef esp_err_t (*config_action_validator_t)(const cJSON *action, char *err, size_t err_len);
void config_set_action_validator(config_action_validator_t fn);

/** State of the stored settings, exposed via GET /api/state. */
typedef struct {
    bool degraded;            /* running on in-RAM defaults that are not on the card (until the next save) */
    bool migrated;            /* this boot copied the settings of an older firmware from the internal flash to the card */
    bool migrate_failed;      /* ... could not copy them (all): tried again at the next boot, scripts are not started */
    bool unchanged;           /* the last save had nothing new, so nothing was written */
    bool history_failed;      /* the last save could not keep the previous version (card full) */
    bool config_recovered;    /* config.json was invalid or unreadable: running on the defaults */
    bool bad_saved;           /* ... and there is a copy of the invalid file in config.json.bad. It also stays config.json until
                               * the next save (while degraded), so that a firmware that accepts it uses it again */
    bool invalid_kept;        /* ... it could not be copied to .bad (or not be read at all): the next save tries again, then
                               * overwrites it */
    int converted_from;       /* this boot converted config.json from this older format (0: no). It is kept as
                               * config.json.format-N */
    bool convert_failed;      /* ... but the result is only in RAM: config.json is unchanged and is converted again next time */
    char note[96];            /* last problem, human readable ("" if none) */
} config_storage_info_t;

/**
 * REQ-0051: the format of config.json if it is newer than what this firmware knows, else 0. Changes nothing. For after
 * storage_mount() and before anything else: with another answer than 0 this firmware must not run on the card.
 */
int config_newer_format(void);

/**
 * Load (or create the default) config from the card, which storage_mount() has mounted. Posts CONFIG_EVT_RELOADED. If the
 * card has never been used by this firmware, the data of an older firmware is first copied from the internal flash. The
 * defaults are written only if there is no config.json. An older format is converted and stored (converted_from); a newer one is
 * ESP_ERR_NOT_SUPPORTED (config_newer_format()), and not touched. If config.json is invalid (it is then copied to config.json.bad) or
 * cannot be read, or the flash cannot be copied, the defaults are used in RAM only (config_storage_info().degraded); a save
 * then keeps the old file as config.json.bad if it can, or is refused until the flash was copied.
 */
esp_err_t config_init(void);
/** Before config_init(): true = do not copy the PC pairing when the data of an older firmware is taken over from the flash. */
void config_skip_old_pairing(bool skip);
/** Snapshot of the storage state. */
void config_storage_info(config_storage_info_t *out);
/** Delete all our data on the card (config and its history, icons, font, scripts, PC pairing) and install the default config.
 *  Other files stay. *erased (optional) is true once deleting began, even if the call then returns an error: the caller must
 *  treat everything stored on the card (e.g. the PC pairing) as gone. */
esp_err_t config_storage_format(bool *erased);

/** Convert a parsed config document of an older format, then validate it. ESP_ERR_NOT_SUPPORTED: made by a newer firmware. */
esp_err_t config_check(cJSON *root, char *err, size_t err_len);
/** What config_set_from_text() checks, without saving anything. ESP_ERR_NO_MEM: not known; other errors: the text is refused. */
esp_err_t config_check_text(const char *text, char *err, size_t err_len);
/** The part of a save that can refuse it because the config.json that it replaces cannot be kept (ESP_ERR_INVALID_STATE): to be
 *  called before other things are changed together with the config. Makes the copy, but does not replace config.json. */
esp_err_t config_prepare_save(char *err, size_t err_len);
/** Validate a parsed config document of the current format. err receives a human readable reason. */
esp_err_t config_validate(const cJSON *root, char *err, size_t err_len);
/**
 * cJSON_Parse() guarded against deep nesting: documents nested deeper than CONFIG_JSON_MAX_DEPTH are rejected
 * before parsing (cJSON recurses; the httpd task stack is only 10KB). err (optional) gets the reason.
 */
cJSON *config_json_parse_limited(const char *text, char *err, size_t err_len);
/** Iterative, string/escape aware nesting check: false if brackets nest deeper than max_depth. */
bool config_json_depth_ok(const char *s, size_t len, int max_depth);
/**
 * Parse + validate + atomically save + swap in + post CONFIG_EVT_RELOADED. The replaced version goes to the history unless
 * nothing changed. `now`: the time of the client (the device has no clock), shown in the history; 0 = unknown.
 */
esp_err_t config_set_from_text(const char *text, time_t now, char *err, size_t err_len);

typedef struct {
    uint32_t id;    /* higher = newer */
    time_t time;    /* when that version was saved; 0 = unknown */
} config_version_t;

/** Previous versions, newest first. Returns the number of entries written to out (<= max). */
int config_history_list(config_version_t *out, int max);
/** Content of one version (free() it), NULL if it does not exist or cannot be read. */
char *config_history_text(uint32_t id);
/** Make version `id` the current config. The current one goes to the history; the "history" setting itself is kept. */
esp_err_t config_history_restore(uint32_t id, time_t now, char *err, size_t err_len);
/** When the current settings were saved (unix seconds, from the clock of the browser); 0 = unknown. */
time_t config_saved_at(void);
/** Before `j` replaces `old` (NULL: none to compare with): keep the "saved_at" of `old` and return true if nothing else differs,
 *  otherwise set it to `now` (0 = unknown: remove it). Whatever `j` brings along is ignored. */
bool config_stamp_saved(cJSON *j, const cJSON *old, time_t now);
/** "saved_at" of a config; 0 if it is missing or cannot be right. */
time_t config_saved_at_of(const cJSON *root);
/** Replace the config with the firmware default (CONFIG_LDP_TEST_DEFAULTS selects the test one). Saved like
 *  config_set_from_text(): the current one goes to the history, a failed save returns the error (err = reason) and keeps the
 *  current config. The "history" setting, icons, scripts, the font and the credentials are NOT touched. */
esp_err_t config_reset_to_default(time_t now, char *err, size_t err_len);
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
 * the card and are dropped on reboot / config_overlay_clear(). config_get_key(), config_get_button_leds() and
 * config_brightness() return the overlaid values, so the normal render signature path picks changes up.
 * Key overlays are per page index (page < 0 = active page); button colours and brightness are global.
 * A config save (PUT /api/config) keeps the overlays.
 */
esp_err_t config_overlay_key_label(int page, int key_index, const char *label);
esp_err_t config_overlay_key_bg(int page, int key_index, uint8_t r, uint8_t g, uint8_t b);
/** State of an on/off key (CONFIG_STATE_UNKNOWN: not known); text: see config_key_t.state_text (cut to 15 bytes), NULL or "" = none. */
esp_err_t config_overlay_key_state(int page, int key_index, config_key_state_t state, const char *text);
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
#define CONFIG_VALUE_TOPIC_LEN 128          /* with the NUL */
#define CONFIG_VALUE_FIELD_LEN 48
/** Where the number of a side screen comes from (knobs[].value, REQ-0065) */
typedef struct {
    char topic[CONFIG_VALUE_TOPIC_LEN];     /* MQTT topic the present value arrives on */
    char field[CONFIG_VALUE_FIELD_LEN];     /* its name in a JSON message; "" = the message is the number */
    double vmin, vmax;
    bool percent;                           /* show the place between vmin and vmax as 0..100 */
} config_knob_source_t;
/** Read `value` of a (validated) knob entry; false = none. */
bool config_knob_source_from_json(const cJSON *knob, config_knob_source_t *out);
/** Put a value that arrived into what the side screen shows. */
void config_knob_source_show(const config_knob_source_t *src, double value, config_knob_disp_t *out);
/** Of knob `knob_id` (1..6) on `page` (< 0: active). */
bool config_get_knob_source(int page, int knob_id, config_knob_source_t *out);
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
/** The name in "builtin:<name>" ([a-z0-9-]{1,32}), or NULL if `icon` is not of that form. The firmware may not know the icon. */
const char *config_icon_builtin(const char *icon);
/** A key that the device itself shows: this text in the middle on bg565, text and built-in icon in white, nothing else. size: config_label_size_t */
void config_key_text(config_key_t *out, const char *label, uint8_t size, uint16_t bg565);
/** What "icon" of a key or side screen may be: a file name or "builtin:<name>". */
bool config_icon_ref_valid(const char *icon);

#ifdef __cplusplus
}
#endif
