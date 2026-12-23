/*
 * Host interface of the script VM: everything the Berry modules `ld` / `net` need from the firmware.
 * The ESP32 implementation is script_host_esp.c; the host-side smoke test provides stubs.
 * All callbacks are invoked on the script task (the only task that touches the Berry VM).
 * Return value convention: 0 = ok, otherwise failure.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SCRIPT_HTTP_MAX_HEADERS 8
#define SCRIPT_HTTP_MAX_BODY    (16 * 1024)   /* response bytes kept; the rest is dropped */

typedef struct {
    const char *method;     /* "GET", "POST", ... */
    const char *url;
    const char *body;       /* may be NULL */
    int n_headers;
    const char *hdr[SCRIPT_HTTP_MAX_HEADERS][2];   /* name, value */
    int timeout_ms;
} script_http_req_t;

typedef struct {
    int status;             /* 0 = transport error */
    char *body;             /* malloc'd, NUL-terminated; caller free()s; may be NULL */
    size_t len;
    char error[64];
} script_http_res_t;

/* Spotify now-playing snapshot (spotify.now_playing()). */
typedef struct {
    bool active;            /* a Spotify device is active; false = nothing to show */
    bool playing;
    bool shuffle;
    int volume;             /* 0..100, -1 unknown */
    char repeat[8];         /* off | context | track */
    char title[96];
    char artist[96];
    char device[48];
} script_spotify_np_t;
#define SCRIPT_SPOTIFY_ERR_LEN 256
/* ld.knob_label(): NULL text/icon and unset flags leave that property alone (Berry nil text = NULL); text "" clears the
 * label, icon "" removes the overlaid icon. */
typedef struct {
    const char *text;
    const char *icon;
    bool has_fg, has_bg;
    uint8_t fg[3], bg[3];
} script_knob_label_t;

#define SCRIPT_KEY_STATE_MAX 15

typedef struct {
    /* page < 0: the active page */
    int (*label)(int page, int key, const char *text);
    int (*bg)(int page, int key, uint8_t r, uint8_t g, uint8_t b);
    /* key < 0: all keys. Goes through the normal render signature path (only changed keys are redrawn). */
    int (*redraw)(int key);
    int (*button_color)(int id, uint8_t r, uint8_t g, uint8_t b);
    int (*vibrate)(int pattern);
    int (*page_index)(int idx);
    int (*page_name)(const char *name);
    int (*brightness)(int level);
    void (*log)(const char *line);
    int (*http)(const script_http_req_t *req, script_http_res_t *res);
    int (*mqtt)(const char *topic, const char *payload, int qos, bool retain);
    int (*wol)(const char *mac, const char *broadcast);
    /* Read SCRIPT_DIR/<name>.be (name without extension) into a malloc'd NUL-terminated buffer. */
    int (*read_script)(const char *name, char **buf, size_t *len);
    void (*set_tick)(int ms);
    uint32_t (*now_ms)(void);
    void (*at)(const char *src, int line);     /* now and then while a script runs: where it is (line 0: unknown); may be NULL */
    /* Named JSON values that survive a restart. save: json NULL deletes; a script_data_result_t. load: *json malloc'd,
     * NULL if it is not there; SCRIPT_DATA_OK or _NO_MEM. */
    int (*save)(const char *name, const char *json);
    int (*load)(const char *name, char **json);
    /* Spotify (blocking on the script task like net.http). Both return 0 = ok, else -1 with err filled (UTF-8). */
    int (*spotify_now_playing)(script_spotify_np_t *np, char *err, size_t err_len);
    /* arg: an int (has_value) or a string (str != NULL), both optional: volume_set = target, volume_up/down = step,
     * play_track / play_playlist = URI or URL, transfer_device = device name or id. */
    int (*spotify_cmd)(const char *op, const char *str, int value, bool has_value, char *err, size_t err_len);
    /* side screens next to the knobs (60x90, knob hardware id 1..6); page < 0: the active page. Runtime overlay only. */
    int (*knob_label)(int page, int knob, const script_knob_label_t *ov);
    int (*knob_value)(int page, int knob, double value, double vmin, double vmax);
    /* state of an on/off key: 1 on, 0 off, -1 unknown; text (<= SCRIPT_KEY_STATE_MAX bytes, may be NULL) is shown instead of On / Off */
    int (*key_state)(int page, int key, int state, const char *text);
} script_host_t;

#ifdef __cplusplus
}
#endif
