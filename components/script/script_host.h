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
} script_host_t;

#ifdef __cplusplus
}
#endif
