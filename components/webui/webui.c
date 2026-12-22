#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/time.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "cJSON.h"
#include "config.h"
#include "actions.h"
#include "loupedeck.h"
#include "netif_eth.h"
#include "esp_event.h"
#include "storage.h"
#include "crashlog.h"
#include "render.h"
#include "script.h"
#include "webui.h"
#include "webui_util.h"

static const char *TAG = "webui";

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");

#define JSON_MAX_BODY CONFIG_MAX_BYTES

static esp_err_t send_json(httpd_req_t *req, const char *status, const char *json)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t send_error(httpd_req_t *req, const char *status, const char *msg)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "error", msg);
    char *t = cJSON_PrintUnformatted(j);
    esp_err_t r = send_json(req, status, t ? t : "{}");
    free(t);
    cJSON_Delete(j);
    return r;
}

/* ---- request guards ---- */

#define BODY_MAX_TIMEOUTS   3          /* consecutive recv timeouts (recv_wait_timeout = 10 s each) */
#define BODY_DEADLINE_MS    30000      /* a small JSON/icon/script body must arrive within 30 s */
#define FONT_DEADLINE_MS    120000     /* a <= 3 MB font upload */
#define TEST_WAIT_MS        11000      /* /api/actions/test: bounded wait for the actions worker (> action timeout cap) */

static int recv_cb(void *ctx, char *buf, size_t len)
{
    int r = httpd_req_recv((httpd_req_t *)ctx, buf, len);
    return r == HTTPD_SOCK_ERR_TIMEOUT ? WEBUI_RECV_TIMEOUT : r;
}

static uint32_t now_cb(void *ctx)
{
    (void)ctx;
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* 408 and close the connection: the unread request body would desynchronise a kept-alive socket. */
static esp_err_t send_timeout(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Connection", "close");
    return send_error(req, "408 Request Timeout", "request body not received in time");
}

static esp_err_t send_cjson(httpd_req_t *req, cJSON *j)
{
    char *t = cJSON_PrintUnformatted(j);
    esp_err_t r = send_json(req, "200 OK", t ? t : "{}");
    free(t);
    cJSON_Delete(j);
    return r;
}

/* Body failure response: 408 on a stalled client, otherwise 400 with msg. */
static esp_err_t body_failed(httpd_req_t *req, webui_read_result_t res, const char *msg)
{
    return res == WEBUI_READ_TIMEOUT ? send_timeout(req) : send_error(req, "400 Bad Request", msg);
}

/* REQ-0010: CSRF protection for state-changing requests */
/*
 * CSRF: every state-changing request (POST/PUT/DELETE) needs "X-LD-Request: 1" (forces a CORS preflight for
 * cross-origin pages, which we never grant) and, if the browser sent Origin, Origin must match Host.
 * Returns true (after sending 403) when the request must be rejected.
 */
static bool csrf_reject(httpd_req_t *req)
{
    char ld[8] = "", origin[128] = "", host[128] = "";
    bool have_origin = false;
    if (httpd_req_get_hdr_value_str(req, "X-LD-Request", ld, sizeof(ld)) != ESP_OK) {
        ld[0] = 0;
    }
    size_t olen = httpd_req_get_hdr_value_len(req, "Origin");
    if (olen > 0) {
        have_origin = true;
        if (olen >= sizeof(origin) || httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK) {
            origin[0] = 0; /* oversized/garbled Origin: treat as mismatching (see below) */
            strlcpy(origin, "null", sizeof(origin));
        }
    }
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) {
        host[0] = 0;
    }
    if (webui_csrf_ok(ld[0] ? ld : NULL, have_origin ? origin : NULL, host)) {
        return false;
    }
    ESP_LOGW(TAG, "CSRF guard rejected %s (X-LD-Request='%s' Origin='%s')", req->uri, ld, origin);
    send_error(req, "403 Forbidden", "missing X-LD-Request: 1 header or cross-origin request");
    return true;
}
#define CSRF_GUARD(req) do { if (csrf_reject(req)) { return ESP_OK; } } while (0)

/* Read the whole body (<= max) into a malloc'd NUL-terminated buffer. *res (optional) tells why it failed. */
static char *read_body(httpd_req_t *req, size_t max, size_t *out_len, webui_read_result_t *res)
{
    webui_read_result_t dummy;
    if (!res) {
        res = &dummy;
    }
    *res = WEBUI_READ_ERR;
    size_t total = req->content_len;
    if (total == 0 || total > max) {
        return NULL;
    }
    char *buf = malloc(total + 1);
    if (!buf) {
        return NULL;
    }
    *res = webui_read_full(recv_cb, now_cb, req, buf, total, total, BODY_MAX_TIMEOUTS, BODY_DEADLINE_MS, NULL, NULL);
    if (*res != WEBUI_READ_OK) {
        free(buf);
        return NULL;
    }
    buf[total] = 0;
    if (out_len) {
        *out_len = total;
    }
    return buf;
}

/* ------------------------------------------------------------------ handlers */

static esp_err_t h_index(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start - 1); /* -1: appended NUL */
}

static esp_err_t h_get_config(httpd_req_t *req)
{
    char *t = config_to_text();
    if (!t) {
        return send_error(req, "500 Internal Server Error", "no config");
    }
    esp_err_t r = send_json(req, "200 OK", t);
    free(t);
    return r;
}

/* The device has no clock: the page sends the time of the browser, which dates the versions in the history. */
#define CLIENT_TIME_MIN 1577836800LL    /* 2020-01-01 */
#define CLIENT_TIME_MAX 4102444800LL    /* 2100-01-01 */

static time_t client_time(httpd_req_t *req)
{
    char v[16];
    long long t = httpd_req_get_hdr_value_str(req, "X-LD-Time", v, sizeof(v)) == ESP_OK ? strtoll(v, NULL, 10) : 0;
    if (t < CLIENT_TIME_MIN || t >= CLIENT_TIME_MAX) {      /* e.g. milliseconds: better none than a wrong one */
        return 0;
    }
    time_t off = time(NULL) - (time_t)t;
    if (off < -2 || off > 2) {      /* also dates the script log, crash reports and files on the card */
        const struct timeval tv = { .tv_sec = (time_t)t };
        settimeofday(&tv, NULL);
    }
    return (time_t)t;
}

/* After a save or restore that worked: "history" is false if the previous version could not be kept, "changed" if there was
 * nothing new to write. */
static esp_err_t send_saved(httpd_req_t *req)
{
    config_storage_info_t si;
    config_storage_info(&si);
    char b[96];
    snprintf(b, sizeof(b), "{\"ok\":true,\"history\":%s,\"changed\":%s,\"saved_at\":%lld}", si.history_failed ? "false" : "true",
             si.unchanged ? "false" : "true", (long long)config_saved_at());
    return send_json(req, "200 OK", b);
}

static esp_err_t h_put_config(httpd_req_t *req)
{
    CSRF_GUARD(req);
    webui_read_result_t rr;
    char *body = read_body(req, JSON_MAX_BODY, NULL, &rr);
    if (!body) {
        return body_failed(req, rr, "empty, oversized or unreadable body");
    }
    char err[256] = "";
    esp_err_t r = config_set_from_text(body, client_time(req), err, sizeof(err));
    free(body);
    if (r == ESP_ERR_INVALID_ARG) {
        return send_error(req, "400 Bad Request", err);
    }
    if (r != ESP_OK) {
        return send_error(req, r == ESP_ERR_INVALID_STATE ? "409 Conflict" : "500 Internal Server Error", err[0] ? err : "save failed");
    }
    return send_saved(req);
}

/* GET /api/config/history : [{"id","time"}], newest first; time = unix seconds, 0 = unknown */
static esp_err_t h_list_history(httpd_req_t *req)
{
    config_version_t *v = calloc(CONFIG_HISTORY_MAX, sizeof(*v));
    if (!v) {
        return send_error(req, "503 Service Unavailable", "out of memory");
    }
    int n = config_history_list(v, CONFIG_HISTORY_MAX);
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "id", v[i].id);
        cJSON_AddNumberToObject(o, "time", (double)v[i].time);
        cJSON_AddItemToArray(arr, o);
    }
    free(v);
    return send_cjson(req, arr);
}

/* "/api/config/history/<id><suffix>" -> id, 0 if it is something else */
static uint32_t history_id(httpd_req_t *req, const char *suffix)
{
    const char *p = req->uri + strlen("/api/config/history/");
    char *end;
    unsigned long id = strtoul(p, &end, 10);
    return end != p && *p != '-' && id <= UINT32_MAX && strcmp(end, suffix) == 0 ? (uint32_t)id : 0;
}

static esp_err_t h_get_history(httpd_req_t *req)
{
    char *t = config_history_text(history_id(req, ""));
    if (!t) {
        return send_error(req, "404 Not Found", "no such version");
    }
    esp_err_t r = send_json(req, "200 OK", t);
    free(t);
    return r;
}

/* POST /api/config/history/<id>/restore */
static esp_err_t h_restore_history(httpd_req_t *req)
{
    CSRF_GUARD(req);
    char err[256] = "";
    esp_err_t r = config_history_restore(history_id(req, "/restore"), client_time(req), err, sizeof(err));
    if (r != ESP_OK) {
        return send_error(req, r == ESP_ERR_NOT_FOUND ? "404 Not Found" : r == ESP_ERR_INVALID_ARG ? "400 Bad Request"
                               : r == ESP_ERR_INVALID_STATE ? "409 Conflict" : "500 Internal Server Error", err[0] ? err : "restore failed");
    }
    return send_saved(req);
}

/* REQ-0001: report the connection state via GET /api/state */
static esp_err_t h_state(httpd_req_t *req)
{
    client_time(req);
    cJSON *j = cJSON_CreateObject();
    char ip[16];
    netif_eth_get_ip(ip, sizeof(ip));
    cJSON_AddStringToObject(j, "ip", ip);
    cJSON_AddStringToObject(j, "version", esp_app_get_description()->version);
    cJSON_AddNumberToObject(j, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(j, "free_heap", (double)esp_get_free_heap_size());
    cJSON_AddNumberToObject(j, "active_page", config_active_page());
    cJSON_AddNumberToObject(j, "page_count", config_page_count());
    cJSON_AddNumberToObject(j, "saved_at", (double)config_saved_at());     /* 0 = unknown */
    cJSON *d = cJSON_AddObjectToObject(j, "loupedeck");
    bool c = ld_is_connected();
    cJSON_AddBoolToObject(d, "connected", c);
    ld_info_t info;
    if (c && ld_get_info(&info) == ESP_OK) {
        cJSON_AddStringToObject(d, "model", info.model);
        cJSON_AddStringToObject(d, "serial", info.serial);
        cJSON_AddStringToObject(d, "firmware", info.version);
    }
    config_storage_info_t si;
    config_storage_info(&si);
    cJSON *st = cJSON_AddObjectToObject(j, "storage");
    cJSON_AddBoolToObject(st, "mounted", true);         /* there is no Web UI without a card */
    cJSON_AddBoolToObject(st, "degraded", si.degraded); /* true: running on RAM defaults that are not on the card */
    cJSON_AddBoolToObject(st, "config_recovered", si.config_recovered);
    cJSON_AddBoolToObject(st, "config_bad_saved", si.bad_saved); /* config.json.bad on the card holds the invalid file */
    cJSON_AddBoolToObject(st, "config_invalid_kept", si.invalid_kept); /* the invalid file is still config.json */
    cJSON_AddBoolToObject(st, "migrated", si.migrated); /* settings copied from the internal flash at this boot */
    cJSON_AddStringToObject(st, "note", si.note);
    char *t = cJSON_PrintUnformatted(j);
    esp_err_t r = send_json(req, "200 OK", t ? t : "{}");
    free(t);
    cJSON_Delete(j);
    return r;
}

/* GET /api/crashes : the last crashes, newest first (from NVS, so also without their report on the card) */
static esp_err_t h_list_crashes(httpd_req_t *req)
{
    crash_summary_t c[CRASH_SLOTS];
    int n = crashlog_list(c);
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        char hex[17];
        for (int b = 0; b < 8; b++) {
            snprintf(hex + b * 2, 3, "%02x", c[i].elf_sha[b]);
        }
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "id", c[i].id);
        cJSON_AddNumberToObject(o, "folder", c[i].folder);
        cJSON_AddStringToObject(o, "kind", crash_kind_name(c[i].kind));
        cJSON_AddNumberToObject(o, "repeats", c[i].repeats);
        cJSON_AddNumberToObject(o, "time", (double)c[i].time);
        cJSON_AddNumberToObject(o, "uptime_s", c[i].uptime_s);
        cJSON_AddStringToObject(o, "detail", c[i].detail);
        cJSON_AddStringToObject(o, "task", c[i].task);
        cJSON_AddStringToObject(o, "handler", c[i].handler);
        cJSON_AddStringToObject(o, "native", c[i].native);
        cJSON_AddStringToObject(o, "source", c[i].source);
        cJSON_AddNumberToObject(o, "line", c[i].line);
        cJSON_AddNumberToObject(o, "pc", c[i].pc);
        cJSON_AddNumberToObject(o, "ra", c[i].ra);
        cJSON_AddNumberToObject(o, "addr", c[i].addr);
        cJSON_AddNumberToObject(o, "cause", c[i].cause);
        cJSON_AddStringToObject(o, "firmware", c[i].fw);
        cJSON_AddStringToObject(o, "elf_sha256", hex);
        cJSON_AddItemToArray(arr, o);
    }
    return send_cjson(req, arr);
}

/* GET /api/crashes/<id> : report.txt from the card, or at least the summary */
static esp_err_t h_get_crash(httpd_req_t *req)
{
    char *end;
    unsigned long id = strtoul(req->uri + strlen("/api/crashes/"), &end, 10);
    char *buf = malloc(CRASH_REPORT_BYTES);
    if (!buf) {
        return send_error(req, "503 Service Unavailable", "out of memory");
    }
    size_t n = id > 0 && id <= CRASH_ID_MAX && *end == 0 ? crashlog_report((uint32_t)id, buf, CRASH_REPORT_BYTES) : 0;
    esp_err_t r;
    if (n > 0) {
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        r = httpd_resp_send(req, buf, n);
    } else {
        r = send_error(req, "404 Not Found", "no such report");
    }
    free(buf);
    return r;
}

static void request_redraw(void)
{
    render_invalidate(); /* drop cached font, change all key signatures */
    esp_event_post(CONFIG_EVENT, CONFIG_EVT_PAGE_CHANGED, NULL, 0, 0); /* UI task redraws all keys */
}

static esp_err_t h_list_icons(httpd_req_t *req)
{
    cJSON *arr = cJSON_CreateArray();
    DIR *d = opendir(CONFIG_ICON_DIR);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (config_icon_name_valid(e->d_name)) {
                cJSON_AddItemToArray(arr, cJSON_CreateString(e->d_name));
            }
        }
        closedir(d);
    }
    char *t = cJSON_PrintUnformatted(arr);
    esp_err_t r = send_json(req, "200 OK", t ? t : "[]");
    free(t);
    cJSON_Delete(arr);
    return r;
}

/* Extract the icon name from "/api/icons/<name>" and normalise (append .rgb565 if missing). */
static bool icon_path_from_uri(httpd_req_t *req, char *path, size_t len, char *name_out, size_t name_len)
{
    const char *prefix = "/api/icons/";
    if (strncmp(req->uri, prefix, strlen(prefix)) != 0) {
        return false;
    }
    char name[48];
    strlcpy(name, req->uri + strlen(prefix), sizeof(name));
    char *q = strchr(name, '?');
    if (q) {
        *q = 0;
    }
    if (!strstr(name, ".rgb565")) {
        strlcat(name, ".rgb565", sizeof(name));
    }
    if (!config_icon_name_valid(name)) {
        return false;
    }
    snprintf(path, len, CONFIG_ICON_DIR "/%s", name);
    if (name_out) {
        strlcpy(name_out, name, name_len);
    }
    return true;
}

#define NAME_CLASH "a file exists whose name differs only in upper/lower case"

static esp_err_t h_post_icon(httpd_req_t *req)
{
    CSRF_GUARD(req);
    char path[96];
    if (!icon_path_from_uri(req, path, sizeof(path), NULL, 0)) {
        return send_error(req, "400 Bad Request", "invalid icon name");
    }
    if (req->content_len != CONFIG_ICON_BYTES) {
        return send_error(req, "400 Bad Request", "body must be exactly 16200 bytes (90x90 RGB565 LE)");
    }
    if (storage_name_clash(path)) {
        return send_error(req, "409 Conflict", NAME_CLASH);
    }
    size_t n = 0;
    webui_read_result_t rr;
    char *buf = read_body(req, CONFIG_ICON_BYTES, &n, &rr);
    if (!buf || n != CONFIG_ICON_BYTES) {
        free(buf);
        return body_failed(req, rr, "could not read body");
    }
    esp_err_t err = storage_write_file(path, buf, n);
    free(buf);
    if (err != ESP_OK) {
        storage_io_failed("saving an icon");
        return send_error(req, "500 Internal Server Error", "writing to the SD card failed");
    }
    request_redraw();
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_get_icon(httpd_req_t *req)
{
    char path[96];
    if (!icon_path_from_uri(req, path, sizeof(path), NULL, 0)) {
        return send_error(req, "400 Bad Request", "invalid icon name");
    }
    char *buf = malloc(CONFIG_ICON_BYTES);
    if (!buf) {
        return send_error(req, "503 Service Unavailable", "out of memory");
    }
    storage_lock();     /* not while sending: a slow client would block the key display */
    FILE *f = fopen(path, "rb");
    bool found = f != NULL;
    size_t n = found ? fread(buf, 1, CONFIG_ICON_BYTES, f) : 0;
    if (found) {
        fclose(f);
    }
    storage_unlock();
    esp_err_t r;
    if (!found) {
        r = send_error(req, "404 Not Found", "no such icon");
    } else {
        httpd_resp_set_type(req, "application/octet-stream");
        r = httpd_resp_send(req, buf, n);
    }
    free(buf);
    return r;
}

static bool delete_file(const char *path)
{
    esp_err_t err = storage_delete(path);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        storage_io_failed("deleting a file");
    }
    return err == ESP_OK;
}

static esp_err_t h_delete_icon(httpd_req_t *req)
{
    CSRF_GUARD(req);
    char path[96];
    if (!icon_path_from_uri(req, path, sizeof(path), NULL, 0)) {
        return send_error(req, "400 Bad Request", "invalid icon name");
    }
    if (!delete_file(path)) {
        return send_error(req, "404 Not Found", "no such icon");
    }
    request_redraw();
    return send_json(req, "200 OK", "{\"ok\":true}");
}

/* ---- label font: /api/fonts/label.ttf (TrueType, <= CONFIG_FONT_MAX_BYTES) ---- */

static bool font_sink(void *ctx, const char *data, size_t len)
{
    return fwrite(data, 1, len, (FILE *)ctx) == len;
}

/* Keep this much of the card free after a font upload so config saves still fit. */
#define FONT_FREE_RESERVE (64 * 1024)

static esp_err_t h_post_font(httpd_req_t *req)
{
    CSRF_GUARD(req);
    size_t total = req->content_len;
    if (total < 1024 || total > CONFIG_FONT_MAX_BYTES) {
        return send_error(req, "400 Bad Request", "body must be a TTF file of 1KB..3MB");
    }
    uint64_t left = storage_free_bytes();
    if (left && 3 * total + FONT_FREE_RESERVE > left) { /* upload, storage_copy_file()'s temporary file and the font */
        return send_error(req, "507 Insufficient Storage", "not enough space on the SD card (64KB must stay free for settings)");
    }
    /* Not STORAGE_TMP_SUFFIX: a file that makes the parser crash must not be installed at the next boot. */
    const char *tmp = CONFIG_FONT_UPLOAD_PATH;
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        storage_io_failed("saving the font");
        return send_error(req, "500 Internal Server Error", "writing to the SD card failed");
    }
    char *chunk = malloc(2048);
    webui_read_result_t rr = WEBUI_READ_ERR;
    if (chunk) {
        rr = webui_read_full(recv_cb, now_cb, req, chunk, total, 2048, BODY_MAX_TIMEOUTS, FONT_DEADLINE_MS, font_sink, f);
    }
    free(chunk);
    const bool write_failed = ferror(f) != 0;       /* in font_sink() */
    bool ok = storage_finish(f, rr == WEBUI_READ_OK);
    if (write_failed || (!ok && rr == WEBUI_READ_OK)) {
        storage_io_failed("saving the font");
    }
    if (rr == WEBUI_READ_TIMEOUT) {
        unlink(tmp);
        return send_timeout(req);
    }
    if (!ok) {
        unlink(tmp);
        return send_error(req, "500 Internal Server Error", "upload failed (connection lost or SD card full?)");
    }
    /* Bounds-check every table stb_truetype will index (render_ttf_check), then let the real parser
     * (LVGL tiny_ttf / stb_truetype) try the file once. */
    const char *why = "";
    if (render_font_probe(tmp, &why) != ESP_OK) {
        unlink(tmp);
        return send_error(req, "400 Bad Request", why && why[0] ? why : "font rejected by the TrueType parser (unsupported or corrupt)");
    }
    const esp_err_t saved = storage_copy_file(tmp, CONFIG_FONT_PATH);
    unlink(tmp);
    if (saved != ESP_OK) {
        storage_io_failed("saving the font");
        return send_error(req, "500 Internal Server Error", "writing to the SD card failed");
    }
    request_redraw();
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_delete_font(httpd_req_t *req)
{
    CSRF_GUARD(req);
    if (!delete_file(CONFIG_FONT_PATH)) {
        return send_error(req, "404 Not Found", "no font uploaded");
    }
    request_redraw();
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_get_font_info(httpd_req_t *req)
{
    struct stat st;
    bool have = stat(CONFIG_FONT_PATH, &st) == 0;
    const char *reason = NULL;
    render_font_state_t fs = render_font_status(&reason);
    static const char *const names[] = { "none", "pending", "loaded", "failed" };
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "present", have);
    cJSON_AddNumberToObject(j, "size", have ? (double)st.st_size : 0.0);
    cJSON_AddStringToObject(j, "state", names[fs]); /* adoption result of the last redraw */
    cJSON_AddStringToObject(j, "reason", reason ? reason : "");
    char *t = cJSON_PrintUnformatted(j);
    esp_err_t r = send_json(req, "200 OK", t ? t : "{}");
    free(t);
    cJSON_Delete(j);
    return r;
}

/* POST /api/actions/test   body: {"action":{...}} or the action object itself.
 * Runs on the actions worker (not on the httpd task) and waits at most TEST_WAIT_MS: 504 if it is still running.
 * "script" actions are queued to the script task, so that is what the wait is for (script_action_test()). */
static esp_err_t h_test_action(httpd_req_t *req)
{
    CSRF_GUARD(req);
    webui_read_result_t rr;
    char *body = read_body(req, 4096, NULL, &rr);
    if (!body) {
        return body_failed(req, rr, "empty or oversized body");
    }
    char perr[64] = "";
    cJSON *j = config_json_parse_limited(body, perr, sizeof(perr));
    free(body);
    if (!j) {
        return send_error(req, "400 Bad Request", perr);
    }
    const cJSON *a = cJSON_GetObjectItem(j, "action");
    if (!a) {
        a = j;
    }
    char err[96] = "";
    esp_err_t r = actions_validate(a, err, sizeof(err));
    if (r != ESP_OK) {
        cJSON_Delete(j);
        return send_error(req, "400 Bad Request", err[0] ? err : "invalid action");
    }
    const cJSON *type = cJSON_GetObjectItem(a, "type");
    char serr[96] = "";
    if (cJSON_IsString(type) && !strcmp(type->valuestring, "script")) {
        /* A script action only queues the call for the script task, so running it on the worker would "succeed" even
         * when the function does not exist or raises. Wait (same bound as the other types) for the real result. */
        if (!script_available()) {
            cJSON_Delete(j);
            return send_error(req, "503 Service Unavailable", "scripting unavailable");
        }
        r = script_action_test(a, TEST_WAIT_MS, serr, sizeof(serr));
    } else {
        r = actions_execute_bounded(a, TEST_WAIT_MS);
    }
    cJSON_Delete(j);
    if (r == ESP_ERR_TIMEOUT) {
        return send_error(req, "504 Gateway Timeout", "action did not finish in time (it may still be running)");
    }
    if (r == ESP_ERR_NO_MEM) {
        return send_error(req, "503 Service Unavailable", "action queue is full, retry later");
    }
    if (r != ESP_OK) {
        return send_error(req, "502 Bad Gateway", serr[0] ? serr : esp_err_to_name(r));
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

/* POST /api/storage/format   body: {"confirm":"FORMAT"}  -- deletes config and history, icons, fonts, scripts and their saved values, logs, crash reports. */
static esp_err_t h_storage_format(httpd_req_t *req)
{
    CSRF_GUARD(req);
    webui_read_result_t rr;
    char *body = read_body(req, 256, NULL, &rr);
    if (!body) {
        return body_failed(req, rr, "body {\"confirm\":\"FORMAT\"} required");
    }
    char perr[64] = "";
    cJSON *j = config_json_parse_limited(body, perr, sizeof(perr));
    free(body);
    const cJSON *c = j ? cJSON_GetObjectItem(j, "confirm") : NULL;
    bool ok = cJSON_IsString(c) && strcmp(c->valuestring, "FORMAT") == 0;
    cJSON_Delete(j);
    if (!ok) {
        return send_error(req, "400 Bad Request", "body {\"confirm\":\"FORMAT\"} required");
    }
    storage_lock();
    esp_err_t r = config_storage_format();
    script_data_clear();        /* also after an error: a part of the files may be gone, and must not come back */
    storage_unlock();
    if (r != ESP_OK) {
        return send_error(req, "500 Internal Server Error", esp_err_to_name(r));
    }
    request_redraw();
    return send_json(req, "200 OK", "{\"ok\":true}");
}

/* ---- scripts: /api/scripts, /api/scripts/{name}.be, /api/scripts/reload, /api/scripts/log ---- */

static bool script_name_from_uri(httpd_req_t *req, char *name, size_t len)
{
    const char *prefix = "/api/scripts/";
    if (strncmp(req->uri, prefix, strlen(prefix)) != 0) {
        return false;
    }
    strlcpy(name, req->uri + strlen(prefix), len);
    char *q = strchr(name, '?');
    if (q) {
        *q = 0;
    }
    return script_name_valid(name);
}

/* Scripting failed to initialise (script_init): every script API answers 503, the rest of the Web UI is unaffected. */
#define REQUIRE_SCRIPTING(req) \
    do { if (!script_available()) return send_error((req), "503 Service Unavailable", "scripting unavailable"); } while (0)

static esp_err_t h_list_scripts(httpd_req_t *req)
{
    REQUIRE_SCRIPTING(req);
    return send_cjson(req, script_store_list());
}

static esp_err_t h_get_script(httpd_req_t *req)
{
    REQUIRE_SCRIPTING(req);
    char name[40];
    if (!script_name_from_uri(req, name, sizeof(name))) {
        return send_error(req, "400 Bad Request", "invalid script name (use [A-Za-z0-9_-]{1,32}.be)");
    }
    char *buf = NULL;
    esp_err_t rr = script_store_read(name, &buf, NULL);
    if (rr != ESP_OK) {
        if (rr != ESP_ERR_NOT_FOUND) {
            return send_error(req, "500 Internal Server Error", "script could not be read");
        }
        return send_error(req, "404 Not Found", "no such script");
    }
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    esp_err_t r = httpd_resp_sendstr(req, buf);
    free(buf);
    return r;
}

static esp_err_t h_put_script(httpd_req_t *req)
{
    CSRF_GUARD(req);
    REQUIRE_SCRIPTING(req);
    char name[40];
    if (!script_name_from_uri(req, name, sizeof(name))) {
        return send_error(req, "400 Bad Request", "invalid script name (use [A-Za-z0-9_-]{1,32}.be)");
    }
    size_t n = 0;
    webui_read_result_t rr;
    char *body = read_body(req, SCRIPT_MAX_BYTES, &n, &rr);
    if (!body) {
        return body_failed(req, rr, "empty, oversized (>32KB) or unreadable body");
    }
    esp_err_t r = script_store_write(name, body, n);
    free(body);
    if (r == ESP_ERR_INVALID_STATE) {
        return send_error(req, "409 Conflict", NAME_CLASH);
    }
    if (r != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "writing to the SD card failed (full?)");
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_delete_script(httpd_req_t *req)
{
    CSRF_GUARD(req);
    REQUIRE_SCRIPTING(req);
    char name[40];
    if (!script_name_from_uri(req, name, sizeof(name))) {
        return send_error(req, "400 Bad Request", "invalid script name");
    }
    if (script_store_delete(name) != ESP_OK) {
        return send_error(req, "404 Not Found", "no such script");
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

/* POST /api/scripts/reload : fresh VM, overlays cleared, main.be re-run. 200 {"ok":true} or 200 {"ok":false,"error":..} on a script error */
static esp_err_t h_reload_scripts(httpd_req_t *req)
{
    CSRF_GUARD(req);
    REQUIRE_SCRIPTING(req);
    char err[160] = "";
    esp_err_t r = script_reload(err, sizeof(err), 8000);
    if (r == ESP_ERR_TIMEOUT || r == ESP_ERR_NO_MEM || r == ESP_ERR_INVALID_STATE) {
        return send_error(req, "503 Service Unavailable", err[0] ? err : "script engine busy");
    }
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", r == ESP_OK);
    if (r != ESP_OK) {
        cJSON_AddStringToObject(j, "error", err);
    }
    return send_cjson(req, j);
}

/* POST /api/scripts/safe_mode/clear : leave safe mode (main.be is loaded again on the next reload / boot) */
static esp_err_t h_clear_safe_mode(httpd_req_t *req)
{
    CSRF_GUARD(req);
    REQUIRE_SCRIPTING(req);
    esp_err_t cr = script_safe_mode_clear();
    if (cr == ESP_ERR_INVALID_STATE) {   /* restart into safe mode committed: clearing now is pointless */
        return send_error(req, "409 Conflict", "the device is restarting into safe mode; clear it after the restart");
    }
    if (cr == ESP_ERR_NOT_FINISHED) {    /* raced with a safe-mode entry that does not restart: retry right away */
        return send_error(req, "409 Conflict", "safe mode was being entered at the same moment; try clearing again");
    }
    if (cr != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "safe mode could not be cleared (NVS write failed)");
    }
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", true);
    return send_cjson(req, j);
}

/* GET /api/scripts/log?since=<seq> : {"next","safe_mode","lines"} */
static esp_err_t h_script_log(httpd_req_t *req)
{
    REQUIRE_SCRIPTING(req);
    uint32_t since = 0;
    char q[32], v[16];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, "since", v, sizeof(v)) == ESP_OK) {
        since = (uint32_t)strtoul(v, NULL, 10);
    }
    return send_cjson(req, script_log_json(since));
}

/* REQ-0009: REST API */
esp_err_t webui_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 16384; /* JSON depth is capped at CONFIG_JSON_MAX_DEPTH before parsing; the font probe runs LVGL/stb_truetype here */
    cfg.max_uri_handlers = 28;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 10;

    httpd_handle_t srv = NULL;
    esp_err_t err = httpd_start(&srv, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start: %s", esp_err_to_name(err));
        return err;
    }
    const httpd_uri_t uris[] = {
        { .uri = "/",                   .method = HTTP_GET,    .handler = h_index },
        { .uri = "/api/config",         .method = HTTP_GET,    .handler = h_get_config },
        { .uri = "/api/config",         .method = HTTP_PUT,    .handler = h_put_config },
        { .uri = "/api/config/history",   .method = HTTP_GET,  .handler = h_list_history },
        { .uri = "/api/config/history/*", .method = HTTP_GET,  .handler = h_get_history },
        { .uri = "/api/config/history/*", .method = HTTP_POST, .handler = h_restore_history },
        { .uri = "/api/crashes",          .method = HTTP_GET,  .handler = h_list_crashes },
        { .uri = "/api/crashes/*",        .method = HTTP_GET,  .handler = h_get_crash },
        { .uri = "/api/state",          .method = HTTP_GET,    .handler = h_state },
        { .uri = "/api/icons",          .method = HTTP_GET,    .handler = h_list_icons },
        { .uri = "/api/icons/*",        .method = HTTP_GET,    .handler = h_get_icon },
        { .uri = "/api/icons/*",        .method = HTTP_POST,   .handler = h_post_icon },
        { .uri = "/api/icons/*",        .method = HTTP_DELETE, .handler = h_delete_icon },
        { .uri = "/api/fonts/label.ttf", .method = HTTP_GET,    .handler = h_get_font_info },
        { .uri = "/api/fonts/label.ttf", .method = HTTP_POST,   .handler = h_post_font },
        { .uri = "/api/fonts/label.ttf", .method = HTTP_DELETE, .handler = h_delete_font },
        { .uri = "/api/actions/test",   .method = HTTP_POST,   .handler = h_test_action },
        { .uri = "/api/storage/format", .method = HTTP_POST,   .handler = h_storage_format },
        /* specific script URIs first: the wildcard below would also match them */
        { .uri = "/api/scripts",        .method = HTTP_GET,    .handler = h_list_scripts },
        { .uri = "/api/scripts/reload", .method = HTTP_POST,   .handler = h_reload_scripts },
        { .uri = "/api/scripts/log",    .method = HTTP_GET,    .handler = h_script_log },
        { .uri = "/api/scripts/safe_mode/clear", .method = HTTP_POST, .handler = h_clear_safe_mode },
        { .uri = "/api/scripts/*",      .method = HTTP_GET,    .handler = h_get_script },
        { .uri = "/api/scripts/*",      .method = HTTP_PUT,    .handler = h_put_script },
        { .uri = "/api/scripts/*",      .method = HTTP_DELETE, .handler = h_delete_script },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        err = httpd_register_uri_handler(srv, &uris[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "register %s: %s", uris[i].uri, esp_err_to_name(err));
            return err;
        }
    }
    ESP_LOGI(TAG, "http server up");
    return ESP_OK;
}
