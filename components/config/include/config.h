/*
 * Persistent configuration (config.json on the SD card, see storage.h) + icon store.
 *
 * config.json schema:
 * {
 *   "brightness": 0..10,
 *   "history": 0..100,          how many previous versions of this file are kept (default 10)
 *   "active_page": 0,
 *   "saved_at": 1766366000,     set by the firmware: when these settings were saved (unix seconds); missing = unknown
 *   "mqtt": { "uri": "mqtt://host:1883" },
 *   "pages": [ {
 *     "name": "Home",
 *     "keys":    [ { "index": 0..14 (Live uses 0..11), "bg": "#RRGGBB", "icon": "name.rgb565", "label": "text", "label_color": "#RRGGBB", "label_size": "small|medium|large",
 *                 "label_pos": "top|center|bottom", "action": {..} } ],
 *     "knobs":   [ { "index": 1..6 (hw id: 1 TL,2 CL,3 BL,4 TR,5 CR,6 BR), "cw": {..}, "ccw": {..}, "press": {..} } ],
 *     "buttons": [ { "index": 0..7, "color": "#RRGGBB", "action": {..} } ]
 *   } ]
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
#define CONFIG_MAX_BYTES     (32 * 1024)
#define CONFIG_MAX_PAGES     16
#define CONFIG_MAX_KEY_INDEX 14   /* Live S has 15 keys; Live uses 0..11 */
#define CONFIG_ICON_BYTES    (90 * 90 * 2)
#define CONFIG_JSON_MAX_DEPTH 16  /* nesting limit enforced before every cJSON_Parse of a request/file (stack safety) */
#define CONFIG_HISTORY_DIR   STORAGE_DATA_DIR "/history"
#define CONFIG_HISTORY_DEFAULT 10
#define CONFIG_HISTORY_MAX   100
#define CONFIG_BAD_PATH      CONFIG_FILE_PATH ".bad"  /* last invalid config.json, kept when defaults replace it */

ESP_EVENT_DECLARE_BASE(CONFIG_EVENT);
typedef enum {
    CONFIG_EVT_RELOADED = 0,    /* whole config replaced (also posted once after init) */
    CONFIG_EVT_PAGE_CHANGED,    /* data: int active page index (data == NULL: just redraw, e.g. icons changed) */
    CONFIG_EVT_OVERLAY_CHANGED, /* a runtime overlay (script) changed: redraw changed keys */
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
} config_key_t;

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
    bool bad_saved;           /* ... and the invalid file was kept as config.json.bad */
    bool invalid_kept;        /* ... it could not be copied to .bad (or not be read at all) and is still config.json: the
                               * next save tries again, then overwrites it */
    char note[96];            /* last problem, human readable ("" if none) */
} config_storage_info_t;

/**
 * Load (or create the default) config from the card, which storage_mount() has mounted. Posts CONFIG_EVT_RELOADED. If the
 * card has never been used by this firmware, the data of an older firmware is first copied from the internal flash. An
 * invalid config.json is copied to config.json.bad before the defaults are written. If config.json cannot be read or the
 * flash cannot be copied, the defaults are used in RAM only (config_storage_info().degraded); a save then keeps the old
 * file as config.json.bad if it can, or is refused until the flash was copied.
 */
esp_err_t config_init(void);
/** Snapshot of the storage state. */
void config_storage_info(config_storage_info_t *out);
/** Delete all our data on the card (config and its history, icons, font, scripts) and install the default config. Other files stay. */
esp_err_t config_storage_format(void);

/** Validate a parsed config document. err receives a human readable reason. */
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
/** Serialise the current config. Caller frees with free(). */
char *config_to_text(void);

int config_page_count(void);
int config_active_page(void);
esp_err_t config_set_active_page(int idx);
esp_err_t config_set_active_page_by_name(const char *name);
int config_brightness(void);
/** Copy MQTT uri (empty string if unset). */
void config_mqtt_uri(char *out, size_t len);

/** Lookups use the *active* page when page < 0. */
bool config_get_key(int page, int key_index, config_key_t *out);
/** Deep copies (caller cJSON_Delete()s). NULL if nothing configured. */
cJSON *config_dup_key_action(int page, int key_index);
cJSON *config_dup_knob_action(int page, int knob_id, config_knob_act_t which);
cJSON *config_dup_button_action(int page, int button_index);
bool config_get_button_color(int page, int button_index, uint8_t *r, uint8_t *g, uint8_t *b);

/*
 * Runtime overlays (used by the script engine). They sit ON TOP of the loaded config, are never written to
 * the card and are dropped on reboot / config_overlay_clear(). config_get_key(), config_get_button_color() and
 * config_brightness() return the overlaid values, so the normal render signature path picks changes up.
 * Key overlays are per page index (page < 0 = active page); button colours and brightness are global.
 * A config save (PUT /api/config) keeps the overlays.
 */
esp_err_t config_overlay_key_label(int page, int key_index, const char *label);
esp_err_t config_overlay_key_bg(int page, int key_index, uint8_t r, uint8_t g, uint8_t b);
esp_err_t config_overlay_button_color(int button_index, uint8_t r, uint8_t g, uint8_t b);
esp_err_t config_overlay_brightness(int level);   /* 0..10 */
/** Drop every overlay. The redraw request can fail (see config_request_redraw()): the overlays are gone anyway. */
esp_err_t config_overlay_clear(void);
/** Ask the UI task to redraw keys whose signature changed (no force). Non-blocking: ESP_ERR_TIMEOUT when the event
 *  queue is full -- the caller must keep its "needs redraw" state and ask again. */
esp_err_t config_request_redraw(void);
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
/** Icon file name rule: [A-Za-z0-9_-]{1,32}.rgb565 */
bool config_icon_name_valid(const char *name);

#ifdef __cplusplus
}
#endif
