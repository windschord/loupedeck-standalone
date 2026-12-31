#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_random.h"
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
#include "pclink.h"
#include "services.h"
#include "webui.h"
#include "webui_util.h"
#include "auth_service.h"
#include "backup.h"
#include "nvs_keep.h"
#include "lwip/sockets.h"

static const char *TAG = "webui";

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");
extern const char icons_js_start[] asm("_binary_icons_js_start");
extern const char icons_js_end[] asm("_binary_icons_js_end");

#define JSON_MAX_BODY CONFIG_MAX_FILE_BYTES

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
 * The result feeds auth_decide(): cookie-authenticated mutating requests still need it, Bearer-token requests do not.
 */
static bool csrf_ok_req(httpd_req_t *req)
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
        return true;
    }
    return false;
}

/* ---- authentication (docs/AUTH.md) ---- */

static char *hdr_dup(httpd_req_t *req, const char *name)
{
    size_t n = httpd_req_get_hdr_value_len(req, name);
    if (n == 0) {
        return NULL;
    }
    char *b = malloc(n + 1);
    if (b && httpd_req_get_hdr_value_str(req, name, b, n + 1) != ESP_OK) {
        free(b);
        b = NULL;
    }
    return b;
}

static void no_store(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
}

static bool is_mutating(httpd_req_t *req)
{
    return req->method != HTTP_GET && req->method != HTTP_HEAD;
}

static bool host_is_local(httpd_req_t *req)
{
    char host[128];
    return httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) == ESP_OK && webui_host_is_local(host);
}

/* Decide; on denial the response is already sent and false is returned. */
static bool require_auth(httpd_req_t *req, auth_policy_t policy, auth_who_t *who)
{
    if (policy == AUTH_POLICY_OPERATION && !host_is_local(req)) {
        policy = AUTH_POLICY_PROTECTED;     /* never without credentials: see webui_host_is_local() */
    }
    char *cookie = hdr_dup(req, "Cookie");
    char *authz = hdr_dup(req, "Authorization");
    bool mut = is_mutating(req);
    bool csrf = mut ? csrf_ok_req(req) : true;
    auth_decision_t d = auth_service_decide(policy, mut, cookie, authz, csrf, who);
    free(cookie);
    free(authz);
    if (d == AUTH_ALLOW) {
        return true;
    }
    no_store(req);
    if (req->content_len > 0) {
        httpd_resp_set_hdr(req, "Connection", "close");   /* the unread body would desynchronise a kept-alive socket */
    }
    switch (d) {
    case AUTH_DENY_CSRF:
        ESP_LOGW(TAG, "CSRF guard rejected %s", req->uri);   /* only here: a valid Bearer request never needs the CSRF header */
        send_error(req, "403 Forbidden", "missing X-LD-Request: 1 header or cross-origin request");
        break;
    case AUTH_DENY_SETUP_REQUIRED:
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Bearer");
        send_error(req, "401 Unauthorized", "setup_required");
        break;
    case AUTH_DENY_ALREADY_SET:
        send_error(req, "409 Conflict", "password is already set");
        break;
    case AUTH_DENY_SESSION_REQUIRED:
        send_error(req, "403 Forbidden", "this needs a password login; API tokens cannot be used here");
        break;
    case AUTH_DENY_CORRUPT:
        send_error(req, "503 Service Unavailable", "credential file is corrupt: reset the password with the device button (docs/AUTH.md)");
        break;
    default:
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Bearer");
        send_error(req, "401 Unauthorized", "unauthorized");
        break;
    }
    return false;
}
/* Every state-changing handler and every protected read starts with this (it includes the CSRF rule). */
#define AUTH_GUARD(req) do { if (!require_auth((req), AUTH_POLICY_PROTECTED, NULL)) { return ESP_OK; } } while (0)
/* REQ-0020 / REQ-0034: only for the handlers listed in scripts/check_auth_guards.sh. The owner may have turned the
 * authentication off for them: `who` (auth_who_t *) then says AUTH_VIA_NONE, and nothing private may be in the answer. */
#define AUTH_GUARD_OPERATION(req, who) do { if (!require_auth((req), AUTH_POLICY_OPERATION, (who))) { return ESP_OK; } } while (0)
#define AUTH_GUARD_POLICY(req, pol) do { if (!require_auth((req), (pol), NULL)) { return ESP_OK; } } while (0)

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
    /* ファーム更新後に古い Web UI がキャッシュから表示されないようにする */
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start - 1); /* -1: appended NUL */
}

/* The built-in icons as SVG, for the page (nothing of the owner in it: public like the page itself). */
static esp_err_t h_icons_js(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/javascript; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, icons_js_start, icons_js_end - icons_js_start - 1); /* -1: appended NUL */
}

static esp_err_t h_get_config(httpd_req_t *req)
{
    AUTH_GUARD(req);
    char *t = config_to_text();
    if (!t) {
        return send_error(req, "500 Internal Server Error", "no config");
    }
    esp_err_t r = send_json(req, "200 OK", t);
    free(t);
    return r;
}

/* The page sends the time of the browser, which dates the versions in the history. The device's own clock may
 * not be set: that needs SNTP (components/pclink) or a password login (take_clock_hint()), never this header, which an API
 * token can send as well. */
#define CLIENT_TIME_MIN 1577836800LL    /* 2020-01-01 */
#define CLIENT_TIME_MAX 4102444800LL    /* 2100-01-01 */

static time_t client_time(httpd_req_t *req)
{
    char v[16];
    long long t = httpd_req_get_hdr_value_str(req, "X-LD-Time", v, sizeof(v)) == ESP_OK ? strtoll(v, NULL, 10) : 0;
    return t < CLIENT_TIME_MIN || t >= CLIENT_TIME_MAX ? 0 : (time_t)t;     /* e.g. milliseconds: better none than a wrong one */
}

/* Names the data on the card: another number after every start and every POST /api/storage/format. Who reads several parts of it (a
 * backup) compares it at the end: one httpd task answers all requests, so a format lies between two of them, never inside one. */
static uint32_t s_data_id;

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
    AUTH_GUARD(req);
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
    AUTH_GUARD(req);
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
    AUTH_GUARD(req);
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
    AUTH_GUARD(req);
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
    auth_who_t who;
    AUTH_GUARD_OPERATION(req, &who);
    no_store(req);
    const bool known = who.via != AUTH_VIA_NONE;    /* false: answered without credentials (REQ-0034) */
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "authenticated", known);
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
        cJSON_AddBoolToObject(d, "side_screens", ld_has_side_screens());
        if (known) {
            cJSON_AddStringToObject(d, "serial", info.serial);
        }
        cJSON_AddStringToObject(d, "firmware", info.version);
    }
    config_storage_info_t si;
    config_storage_info(&si);
    cJSON *st = cJSON_AddObjectToObject(j, "storage");
    if (known) {
        cJSON_AddNumberToObject(st, "data_id", s_data_id);
    }
    cJSON_AddBoolToObject(st, "mounted", true);         /* there is no Web UI without a card */
    cJSON_AddBoolToObject(st, "degraded", si.degraded); /* true: running on RAM defaults that are not on the card */
    cJSON_AddBoolToObject(st, "config_recovered", si.config_recovered);
    cJSON_AddBoolToObject(st, "config_bad_saved", si.bad_saved); /* config.json.bad on the card holds the invalid file */
    cJSON_AddBoolToObject(st, "config_invalid_kept", si.invalid_kept); /* there is no such copy: a save tries again, then overwrites */
    cJSON_AddNumberToObject(st, "config_converted_from", si.converted_from);    /* 0: no; see config.h for these two */
    cJSON_AddBoolToObject(st, "config_convert_failed", si.convert_failed);
    cJSON_AddBoolToObject(st, "migrate_failed", si.migrate_failed);     /* they are still only there */
    cJSON_AddBoolToObject(st, "migrated", si.migrated); /* settings copied from the internal flash at this boot */
    if (known) {
        cJSON_AddStringToObject(st, "note", si.note);   /* free text: may quote the settings */
        cJSON *nv = cJSON_AddObjectToObject(j, "nvs");  /* password, API tokens and service links in the internal flash */
        bool unsaved = false;
        for (int i = 0; i < svc_count(); i++) {
            svc_status_t ss;
            services_status(svc_at(i), &ss);
            unsaved |= ss.not_saved;
        }
        cJSON_AddBoolToObject(nv, "read_only", nvs_keep_read_only());
        cJSON_AddBoolToObject(nv, "links_not_saved", unsaved);
        cJSON_AddBoolToObject(nv, "api_auth_not_saved", auth_service_ops_unsaved());
    }
    char *t = cJSON_PrintUnformatted(j);
    esp_err_t r = send_json(req, "200 OK", t ? t : "{}");
    free(t);
    cJSON_Delete(j);
    return r;
}

/* GET /api/crashes : the last crashes, newest first (from NVS, so also without their report on the card) */
static esp_err_t h_list_crashes(httpd_req_t *req)
{
    AUTH_GUARD(req);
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
    AUTH_GUARD(req);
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
    AUTH_GUARD(req);
    cJSON *arr = cJSON_CreateArray();
    DIR *d = opendir(CONFIG_ICON_DIR);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (config_icon_name_valid(e->d_name)) {
                char path[sizeof(CONFIG_ICON_DIR) + 256];   /* d_name is up to 255 bytes (the name rule keeps it <= 39) */
                struct stat st;
                snprintf(path, sizeof(path), CONFIG_ICON_DIR "/%s", e->d_name);
                cJSON *o = cJSON_CreateObject();
                if (o && stat(path, &st) == 0) {   /* size tells key icons (16200) from side-screen icons (10800) */
                    cJSON_AddStringToObject(o, "name", e->d_name);
                    cJSON_AddNumberToObject(o, "size", (double)st.st_size);
                    cJSON_AddItemToArray(arr, o);
                } else {
                    cJSON_Delete(o);
                }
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
    AUTH_GUARD(req);
    char path[96];
    if (!icon_path_from_uri(req, path, sizeof(path), NULL, 0)) {
        return send_error(req, "400 Bad Request", "invalid icon name");
    }
    /* 90x90 key icon (16200 bytes) or 60x90 side-screen icon (10800 bytes): the renderer uses the file size to tell them apart */
    if (req->content_len != CONFIG_ICON_BYTES && req->content_len != CONFIG_SIDE_ICON_BYTES) {
        return send_error(req, "400 Bad Request", "body must be exactly 16200 bytes (90x90 RGB565 LE key icon) or 10800 bytes (60x90 side screen icon)");
    }
    if (storage_name_clash(path)) {
        return send_error(req, "409 Conflict", NAME_CLASH);
    }
    size_t want = req->content_len;
    size_t n = 0;
    webui_read_result_t rr;
    char *buf = read_body(req, want, &n, &rr);
    if (!buf || n != want) {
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
    AUTH_GUARD(req);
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
    AUTH_GUARD(req);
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
    AUTH_GUARD(req);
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
    AUTH_GUARD(req);
    if (!delete_file(CONFIG_FONT_PATH)) {
        return send_error(req, "404 Not Found", "no font uploaded");
    }
    request_redraw();
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_get_font_info(httpd_req_t *req)
{
    AUTH_GUARD(req);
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
    AUTH_GUARD(req);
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

/* REQ-0035: POST /api/press   body: {"key":0..14} or {"button":0..7}
 * Same as a tap on that key / round button of the device: whatever the active page (and the script) has assigned to it runs.
 * Unlike /api/actions/test the caller cannot say what to run, so this may be open without credentials. A round button pressed
 * here never counts for the physical password reset (ld_button_evt_t.remote). 200 = queued, not finished; 503 = not pressed. */
static esp_err_t h_press(httpd_req_t *req)
{
    AUTH_GUARD_OPERATION(req, NULL);
    webui_read_result_t rr;
    char *body = read_body(req, 128, NULL, &rr);
    if (!body) {
        return body_failed(req, rr, "body {\"key\":0} or {\"button\":0} required");
    }
    cJSON *j = config_json_parse_limited(body, NULL, 0);
    free(body);
    const cJSON *key = j ? cJSON_GetObjectItem(j, "key") : NULL;
    const cJSON *button = j ? cJSON_GetObjectItem(j, "button") : NULL;
    const cJSON *v = key ? key : button;
    const int max = key ? CONFIG_MAX_KEY_INDEX : CONFIG_BUTTON_COUNT - 1;
    const bool ok = v && !(key && button) && cJSON_IsNumber(v) && v->valuedouble >= 0 && v->valuedouble <= max &&
                    v->valuedouble == (double)v->valueint;
    const int idx = ok ? v->valueint : 0;
    const bool is_key = key != NULL;
    cJSON_Delete(j);
    if (!ok) {
        return send_error(req, "400 Bad Request", "need either key (0..14) or button (0..7)");
    }
    esp_err_t r;
    if (is_key) {
        ld_touch_evt_t e = { .phase = LD_TOUCH_START, .screen = LD_SCREEN_CENTER, .key = (int8_t)idx, .remote = true };
        r = esp_event_post(LD_EVENT, LD_EVT_TOUCH, &e, sizeof(e), pdMS_TO_TICKS(200));
        if (r == ESP_OK) {      /* pressed: the release has to follow, and a retry would press again */
            e.phase = LD_TOUCH_END;
            esp_event_post(LD_EVENT, LD_EVT_TOUCH, &e, sizeof(e), pdMS_TO_TICKS(2000));
        }
    } else {
        ld_button_evt_t e = { .id = (uint8_t)(LD_ID_BUTTON_FIRST + idx), .pressed = true, .remote = true };
        r = esp_event_post(LD_EVENT, LD_EVT_BUTTON, &e, sizeof(e), pdMS_TO_TICKS(200));
        if (r == ESP_OK) {
            e.pressed = false;
            esp_event_post(LD_EVENT, LD_EVT_BUTTON, &e, sizeof(e), pdMS_TO_TICKS(2000));
        }
    }
    if (r != ESP_OK) {
        return send_error(req, "503 Service Unavailable", "busy, retry later");
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

/* REQ-0055: what the last unpair could not store, and what to do; NULL: nothing */
static const char *unpair_warning(esp_err_t e)
{
    switch (e) {
    case ESP_OK:
        return NULL;
    case ESP_ERR_NOT_FINISHED:      /* only what an older firmware left in the flash could come back */
        return "PC 連携は解除しましたが、そのことを本体に保存できませんでした。別の SD カードを挿すと、以前のファームウェアの時の PC 連携が戻ることがあります。その時はもう一度解除してください。";
    case ESP_ERR_INVALID_STATE:     /* pclink_init() failed: nothing was done */
        return "PC 連携の機能が動いていないため、登録があるかを確かめられず、解除もできません。再起動した後に、もう一度解除してください。";
    default:
        return "PC 連携は解除しましたが、SD カードから登録を消せませんでした。再起動すると連携が戻ることがあるので、もう一度解除してください。";
    }
}

/* what the "連携" tab says about the PC app besides its state; NULL: nothing */
static const char *pc_warning(const pclink_status_t *st)
{
    const char *w = unpair_warning(st->unpair_err);
    if (!w && st->unreadable) {
        w = st->state == PCLINK_DISABLED
                ? "起動時の自己診断に失敗したため、PC 連携を止めています。SD カードを人に渡す前には、解除して登録を消してください。"
                : "SD カードにある PC 連携の登録を読めないため、連携していません。再起動すると、読めて連携が戻ることがあります。もう使わない時は、解除して登録を消してください。";
    }
    return w;
}

/* also: a second thing to say, "" if none */
static esp_err_t send_unpaired(httpd_req_t *req, esp_err_t unpaired, const char *also)
{
    const char *w = unpair_warning(unpaired);
    char text[512];
    snprintf(text, sizeof(text), "%s%s", also, w ? w : "");
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", true);
    if (text[0]) {
        cJSON_AddStringToObject(j, "warning", text);
    }
    return send_cjson(req, j);
}

/* POST /api/storage/format   body: {"confirm":"FORMAT"}  -- deletes config and history, icons, fonts, scripts and their saved
 * values, crash reports and the PC pairing record, and ends the running script (safe mode stays as it is). Destructive like pair /
 * unpair, so password session only (an API token must not be able to drop the PC link). */
static esp_err_t h_storage_format(httpd_req_t *req)
{
    AUTH_GUARD_POLICY(req, AUTH_POLICY_SESSION_ONLY);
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
    bool erased = false;
    s_data_id++;        /* also when it fails: some files may be gone */
    storage_lock();
    esp_err_t r = config_storage_format(&erased);
    script_data_clear();        /* also after an error: what is gone must not come back */
    storage_unlock();
    /* not with the storage locked: pclink takes its own lock first, the script task may wait for the card */
    if (erased) {
        pclink_unpair();        /* its record is gone: forget it in RAM as well */
    }
    /* Whatever r says, the script files were the first to go. Here, not in the page: nobody may be there any more to ask for it. */
    const bool stopped = script_stop(8000) == ESP_OK;
    request_redraw();
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "format: %s", esp_err_to_name(r));
        char text[640];
        snprintf(text, sizeof(text), "%s%s%s",
                 erased ? "SD カードに消せないものが残ったか、初期設定を用意できませんでした。"
                        : "SD カードに書き込めません。アイコン・フォント・スクリプトだけが消えていることがあります。",
                 stopped ? "動いていたスクリプトは止めました。" : "動いていたスクリプトを止められたかは確かめられませんでした。",
                 erased ? "再起動すると、残っている設定・スクリプトや PC アプリとの連携が戻ることがあります。もう一度全消去してください。"
                        : "再起動すると、残っているスクリプトがまた動くことがあります。もう一度全消去してください。続く時は、SD カードを確かめてください。");
        return send_error(req, "500 Internal Server Error", text);
    }
    /* credentials live in NVS (not on the card): a format leaves the password and API tokens untouched (docs/AUTH.md) */
    /* the record on the card is gone; what can be left is one that an older firmware put in the flash */
    return send_unpaired(req, pclink_old_pairing_gone() ? ESP_OK : ESP_ERR_NOT_FINISHED,
                         stopped ? "" : "スクリプトを止められたか確かめられませんでした。本体を再起動すると止まります。");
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
    AUTH_GUARD(req);
    REQUIRE_SCRIPTING(req);
    return send_cjson(req, script_store_list());
}

static esp_err_t h_get_script(httpd_req_t *req)
{
    AUTH_GUARD(req);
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
    AUTH_GUARD(req);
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
    AUTH_GUARD(req);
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
    AUTH_GUARD(req);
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
    AUTH_GUARD(req);
    REQUIRE_SCRIPTING(req);
    esp_err_t cr = script_safe_mode_clear();
    if (cr != ESP_OK) {     /* 409: the device is restarting into safe mode, or safe mode is just being entered */
        return send_error(req, cr == ESP_ERR_INVALID_STATE || cr == ESP_ERR_NOT_FINISHED ? "409 Conflict" : "500 Internal Server Error",
                          script_safe_mode_clear_error(cr));
    }
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", true);
    return send_cjson(req, j);
}

/* GET /api/scripts/log?since=<seq> : {"next","safe_mode","lines"} */
static esp_err_t h_script_log(httpd_req_t *req)
{
    AUTH_GUARD(req);
    REQUIRE_SCRIPTING(req);
    uint32_t since = 0;
    char q[32], v[16];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, "since", v, sizeof(v)) == ESP_OK) {
        since = (uint32_t)strtoul(v, NULL, 10);
    }
    return send_cjson(req, script_log_json(since));
}

/* REQ-0009: REST API */
/*
 * ---- PC agent link: /api/pc ----
 *   GET    /api/pc            status (never contains the token)
 *   GET    /api/pc/discover   mDNS scan for agents (blocks at most 2 s; a scan younger than 5 s is served from a cache)
 *   POST   /api/pc/pair       body {"code":"123456","host":"192.168.1.20","port":47800,"agent_id":"..."}  (host/port/agent_id optional) -> 202
 *   DELETE /api/pc            forget the pairing
 * These endpoints decide what the device may do to a PC (pairing = a credential for remote keystrokes), so all four are
 * behind the web UI authentication (docs/AUTH.md): status / discover accept a session or an API token, pair / unpair
 * only a password session (like token management: an API token must not be able to re-point the PC link).
 * POST /api/pc/pair is refused (409) while a pairing exists: unpair first.
 */
static const char *pc_state_name(pclink_state_t st)
{
    switch (st) {
    case PCLINK_UNPAIRED: return "unpaired";
    case PCLINK_WAITING: return "waiting";
    case PCLINK_CONNECTING: return "connecting";
    case PCLINK_CONNECTED: return "connected";
    case PCLINK_AUTH_FAILED: return "auth_failed";
    case PCLINK_DISABLED: return "disabled";
    }
    return "unknown";
}

static esp_err_t h_pc_status(httpd_req_t *req)
{
    AUTH_GUARD(req);
    no_store(req);      /* docs/AUTH.md: protected reads are never cached (agent, mute state) */
    pclink_status_t st;
    pclink_get_status(&st);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "state", pc_state_name(st.state));
    cJSON_AddBoolToObject(j, "paired", st.paired);
    cJSON_AddNumberToObject(j, "pairing", st.pairing);  /* for DELETE /api/pc?pairing=N */
    cJSON_AddBoolToObject(j, "time_synced", st.time_synced);
    if (st.paired) {
        cJSON_AddStringToObject(j, "agent_id", st.agent_id);
        cJSON_AddStringToObject(j, "agent_name", st.agent_name);
        cJSON_AddStringToObject(j, "host", st.host);
        cJSON_AddNumberToObject(j, "port", st.port);
    }
    cJSON_AddStringToObject(j, "error", st.error);
    static const char *const ps[] = { "idle", "running", "ok", "failed" };
    cJSON *p = cJSON_AddObjectToObject(j, "pair");
    cJSON_AddStringToObject(p, "state", ps[st.pair_state <= PCLINK_PAIR_FAILED ? st.pair_state : 0]);
    cJSON_AddStringToObject(p, "error", st.pair_error);
    cJSON_AddStringToObject(j, "mute", st.mute);
    cJSON_AddNumberToObject(j, "overlays", st.overlays);
    cJSON_AddNumberToObject(j, "rx_dropped", st.rx_dropped);
    if (pc_warning(&st)) {
        cJSON_AddStringToObject(j, "warning", pc_warning(&st));
    }
    return send_cjson(req, j);
}

static esp_err_t h_pc_discover(httpd_req_t *req)
{
    AUTH_GUARD(req);
    no_store(req);
    pclink_agent_t *a = calloc(6, sizeof(*a));
    if (!a) {
        return send_error(req, "500 Internal Server Error", "out of memory");
    }
    size_t n = pclink_discover(a, 6, 2000);
    cJSON *arr = cJSON_CreateArray();
    for (size_t i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", a[i].id);
        cJSON_AddStringToObject(o, "name", a[i].name);
        cJSON_AddStringToObject(o, "host", a[i].host);
        cJSON_AddNumberToObject(o, "port", a[i].port);
        cJSON_AddItemToArray(arr, o);
    }
    free(a);
    return send_cjson(req, arr);
}

static esp_err_t h_pc_pair(httpd_req_t *req)
{
    AUTH_GUARD_POLICY(req, AUTH_POLICY_SESSION_ONLY);   /* includes the CSRF rule for this mutating request */
    webui_read_result_t rr;
    char *body = read_body(req, 512, NULL, &rr);
    if (!body) {
        return body_failed(req, rr, "body {\"code\":\"123456\"} required");
    }
    cJSON *j = config_json_parse_limited(body, NULL, 0);
    free(body);   /* the code is single-use but still not kept around */
    const cJSON *code = j ? cJSON_GetObjectItem(j, "code") : NULL;
    const cJSON *host = j ? cJSON_GetObjectItem(j, "host") : NULL;
    const cJSON *port = j ? cJSON_GetObjectItem(j, "port") : NULL;
    const cJSON *aid = j ? cJSON_GetObjectItem(j, "agent_id") : NULL;
    esp_err_t r = ESP_ERR_INVALID_ARG;
    if (cJSON_IsString(code) && (!host || cJSON_IsString(host)) && (!aid || cJSON_IsString(aid)) &&
        (!port || (cJSON_IsNumber(port) && port->valuedouble >= 1 && port->valuedouble <= 65535 &&
                  port->valuedouble == (double)(uint16_t)port->valuedouble))) {     /* an integer: 47800.5 is not 47800 */
        r = pclink_pair_start(code->valuestring, host ? host->valuestring : NULL, port ? (uint16_t)port->valuedouble : 0,
                              aid ? aid->valuestring : NULL);
    }
    cJSON_Delete(j);
    if (r == ESP_ERR_INVALID_STATE) {
        return send_error(req, "409 Conflict", "unpair first: this device is already paired");
    }
    if (r == ESP_ERR_NOT_FINISHED) {
        return send_error(req, "409 Conflict", "a pairing is already running");
    }
    if (r == ESP_ERR_NOT_SUPPORTED) {
        return send_error(req, "503 Service Unavailable", "the PC link is unavailable (crypto self-test failed or it could not start)");
    }
    if (r != ESP_OK) {
        return send_error(req, "400 Bad Request", "need code (6 digits); optional host, port (1..65535), agent_id");
    }
    return send_json(req, "202 Accepted", "{\"ok\":true,\"pending\":true}");
}

static esp_err_t h_pc_unpair(httpd_req_t *req)
{
    AUTH_GUARD_POLICY(req, AUTH_POLICY_SESSION_ONLY);
    uint32_t pairing = 0;
    const int only = webui_query_u32(req->uri, "pairing", &pairing);
    if (only < 0) {
        return send_error(req, "400 Bad Request", "the query must be ?pairing=N, N from GET /api/pc (or none)");
    }
    esp_err_t r = only ? pclink_unpair_only(pairing) : pclink_unpair();
    if (r == ESP_ERR_INVALID_VERSION) {
        return send_error(req, "409 Conflict", "PC アプリの登録が、画面で確かめた後に変わったため、解除しませんでした。今の相手を確かめてから、もう一度解除してください。");
    }
    request_redraw();
    return r == ESP_OK || r == ESP_ERR_NOT_FINISHED ? send_unpaired(req, r, "")
                                                    : send_error(req, "500 Internal Server Error", unpair_warning(r));
}

/* ---- /api/auth/ endpoints: login, setup, logout, password, tokens ---- */

#define AUTH_BODY_MAX 512
#define MSG_PW_CHARS "パスワードは半角英数字と記号のみ使えます（スペース不可）"
#define MSG_PW_SHORT "パスワードは12文字以上にしてください"
#define MSG_PW_LONG  "パスワードは128文字以内にしてください"

static uint32_t client_ip(httpd_req_t *req)
{
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&ss, &sl) != 0) {
        return 0;
    }
    if (ss.ss_family == AF_INET) {
        return ((struct sockaddr_in *)&ss)->sin_addr.s_addr;
    }
#if LWIP_IPV6
    if (ss.ss_family == AF_INET6) {
        const uint8_t *b = ((struct sockaddr_in6 *)&ss)->sin6_addr.s6_addr;
        uint32_t h = 2166136261u;   /* FNV-1a over the address (IPv4-mapped addresses differ only in the last 4 bytes) */
        for (int i = 0; i < 16; i++) {
            h = (h ^ b[i]) * 16777619u;
        }
        return h;
    }
#endif
    return 0;
}

/* Read + parse a small JSON body; *keep_body is wiped by the caller through auth_json_free(). */
typedef struct { char *body; size_t len; cJSON *j; } auth_json_t;

static void auth_json_free(auth_json_t *a)
{
    if (a->j) {
        const cJSON *it;
        cJSON_ArrayForEach(it, a->j) {
            if (cJSON_IsString(it) && it->valuestring) {
                auth_wipe(it->valuestring, strlen(it->valuestring));   /* password / current / new */
            }
        }
        cJSON_Delete(a->j);
    }
    if (a->body) {
        auth_wipe(a->body, a->len);
        free(a->body);
    }
    memset(a, 0, sizeof(*a));
}

/* false: an error response was sent */
static bool auth_json_read(httpd_req_t *req, auth_json_t *a)
{
    memset(a, 0, sizeof(*a));
    webui_read_result_t rr;
    a->body = read_body(req, AUTH_BODY_MAX, &a->len, &rr);
    if (!a->body) {
        body_failed(req, rr, "empty, oversized or unreadable body");
        return false;
    }
    char perr[64] = "";
    a->j = config_json_parse_limited(a->body, perr, sizeof(perr));
    if (!a->j) {
        send_error(req, "400 Bad Request", perr);
        auth_json_free(a);
        return false;
    }
    return true;
}

static const char *json_str(const cJSON *j, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(j, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static void take_clock_hint(const cJSON *j)
{
    const cJSON *v = cJSON_GetObjectItem(j, "now");
    if (cJSON_IsNumber(v) && v->valuedouble > 0 && v->valuedouble < 4294967295.0) {
        auth_service_clock_hint((uint32_t)v->valuedouble);   /* the device has no RTC: borrow the browser's clock once */
    }
}

static esp_err_t send_pw_error(httpd_req_t *req, auth_err_t e)
{
    no_store(req);
    switch (e) {
    case AUTH_E_PW_CHARS: return send_error(req, "400 Bad Request", MSG_PW_CHARS);
    case AUTH_E_PW_SHORT: return send_error(req, "400 Bad Request", MSG_PW_SHORT);
    case AUTH_E_PW_LONG:  return send_error(req, "400 Bad Request", MSG_PW_LONG);
    case AUTH_E_IO:       return send_error(req, "503 Service Unavailable", "パスワードを保存できませんでした。" NVS_KEEP_ADVICE);
    case AUTH_E_STATE:    return send_error(req, "409 Conflict", "password is already set or the credential file is corrupt");
    default:              return send_error(req, "500 Internal Server Error", "internal error");
    }
}

static esp_err_t send_wait(httpd_req_t *req, uint32_t wait_ms)
{
    char ra[12];
    snprintf(ra, sizeof(ra), "%u", (unsigned)((wait_ms + 999) / 1000));
    httpd_resp_set_hdr(req, "Retry-After", ra);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "error", "ログイン試行が多すぎます。しばらく待ってから再試行してください");
    cJSON_AddNumberToObject(j, "retry_after_s", (double)((wait_ms + 999) / 1000));
    char *t = cJSON_PrintUnformatted(j);
    esp_err_t r = send_json(req, "429 Too Many Requests", t ? t : "{}");
    free(t);
    cJSON_Delete(j);
    return r;
}

static esp_err_t send_session_ok(httpd_req_t *req, const char *sid)
{
    char ck[160];
    if (!auth_cookie_set_str(ck, sizeof(ck), sid)) {
        return send_error(req, "500 Internal Server Error", "cookie");
    }
    httpd_resp_set_hdr(req, "Set-Cookie", ck);
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_health(httpd_req_t *req)
{
    no_store(req);
    return send_json(req, "200 OK", "{\"ok\":true}");
}

/* GET /api/auth/status : what the page needs to choose between setup / login / the editor. No secrets. */
static esp_err_t h_auth_status(httpd_req_t *req)
{
    no_store(req);
    auth_who_t who;
    char *cookie = hdr_dup(req, "Cookie");
    char *authz = hdr_dup(req, "Authorization");
    auth_decision_t d = auth_service_decide(AUTH_POLICY_PROTECTED, false, cookie, authz, true, &who);
    free(cookie);
    free(authz);
    auth_kind_t k = auth_service_kind();
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "state", k == AUTH_SET ? "set" : (k == AUTH_UNSET ? "unset" : "corrupt"));
    cJSON_AddBoolToObject(j, "authenticated", d == AUTH_ALLOW);
    cJSON_AddStringToObject(j, "via", d != AUTH_ALLOW ? "none" : (who.via == AUTH_VIA_TOKEN ? "token" : "session"));
    cJSON_AddBoolToObject(j, "api_auth_required", !auth_service_ops_open());
    return send_cjson(req, j);
}

/* REQ-0034: PUT /api/auth/settings   {"api_auth_required":bool}   (password session only, like the tokens: a leaked token must
 * not be able to open the API) */
static esp_err_t h_auth_settings(httpd_req_t *req)
{
    AUTH_GUARD_POLICY(req, AUTH_POLICY_SESSION_ONLY);
    no_store(req);
    auth_json_t a;
    if (!auth_json_read(req, &a)) {
        return ESP_OK;
    }
    const cJSON *v = cJSON_GetObjectItem(a.j, "api_auth_required");
    const bool valid = cJSON_IsBool(v), required = cJSON_IsTrue(v);
    auth_json_free(&a);
    if (!valid) {
        return send_error(req, "400 Bad Request", "api_auth_required (true or false) required");
    }
    const auth_err_t e = auth_service_set_ops_open(!required);
    if (e != AUTH_OK) {
        return e == AUTH_E_STATE ? send_error(req, "409 Conflict", "no password is set")
               : required ? send_error(req, "503 Service Unavailable", "認証は必須に戻りましたが、保存できませんでした。再起動するとオフに戻るので、もう一度お試しください")
                          : send_error(req, "503 Service Unavailable", "API の認証の変更を保存できませんでした。" NVS_KEEP_ADVICE);
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_auth_setup(httpd_req_t *req)
{
    AUTH_GUARD_POLICY(req, AUTH_POLICY_SETUP);
    no_store(req);
    auth_json_t a;
    if (!auth_json_read(req, &a)) {
        return ESP_OK;
    }
    const char *pw = json_str(a.j, "password");
    const char *code = json_str(a.j, "code");   /* one-time code shown on the Loupedeck screen */
    esp_err_t r;
    if (!pw) {
        r = send_error(req, "400 Bad Request", "password required");
    } else {
        char sid[AUTH_SESSION_ID_LEN + 1];
        uint32_t wait = 0;
        auth_err_t e = auth_service_setup(pw, strlen(pw), code ? code : "", code ? strlen(code) : 0, client_ip(req), sid, &wait);
        if (e == AUTH_OK) {
            take_clock_hint(a.j);   /* only after the code and password were accepted */
            r = send_session_ok(req, sid);
        } else if (e == AUTH_E_WAIT) {
            r = send_wait(req, wait);
        } else if (e == AUTH_E_BADCODE) {
            r = send_error(req, "403 Forbidden", "本体の画面に表示されたコードが違います（入力し直してください）");
        } else if (e == AUTH_E_LOCKED) {
            r = send_error(req, "423 Locked", "セットアップは失敗が続いたため停止しました。本体の右端の丸ボタンを押すと再開できます");
        } else {
            r = send_pw_error(req, e);
        }
        auth_wipe(sid, sizeof(sid));
    }
    auth_json_free(&a);
    return r;
}

static esp_err_t h_auth_login(httpd_req_t *req)
{
    AUTH_GUARD_POLICY(req, AUTH_POLICY_PUBLIC_CSRF);
    no_store(req);
    auth_json_t a;
    if (!auth_json_read(req, &a)) {
        return ESP_OK;
    }
    const char *pw = json_str(a.j, "password");
    esp_err_t r;
    if (!pw) {
        r = send_error(req, "400 Bad Request", "password required");
    } else {
        char sid[AUTH_SESSION_ID_LEN + 1];
        uint32_t wait = 0;
        auth_err_t e = auth_service_login(pw, strlen(pw), client_ip(req), sid, &wait);
        if (e == AUTH_OK) {
            take_clock_hint(a.j);   /* only after the password was verified */
            r = send_session_ok(req, sid);
        } else if (e == AUTH_E_WAIT) {
            r = send_wait(req, wait);
        } else if (e == AUTH_E_BADPW) {
            if (wait) {
                httpd_resp_set_hdr(req, "Retry-After", "1");
            }
            r = send_error(req, "401 Unauthorized", "パスワードが違います");
        } else if (e == AUTH_E_STATE) {
            r = send_error(req, "409 Conflict", auth_service_kind() == AUTH_UNSET ? "setup_required" : "credential file is corrupt");
        } else {
            r = send_error(req, "500 Internal Server Error", "internal error");
        }
        auth_wipe(sid, sizeof(sid));
    }
    auth_json_free(&a);
    return r;
}

static esp_err_t h_auth_logout(httpd_req_t *req)
{
    AUTH_GUARD_POLICY(req, AUTH_POLICY_PUBLIC_CSRF);
    no_store(req);
    char *cookie = hdr_dup(req, "Cookie");
    char sid[AUTH_SESSION_ID_LEN + 2];
    if (cookie && auth_cookie_get(cookie, AUTH_COOKIE_NAME, sid, sizeof(sid))) {
        auth_service_logout(sid, strlen(sid));
    }
    free(cookie);
    char ck[96];
    if (auth_cookie_clear_str(ck, sizeof(ck))) {
        httpd_resp_set_hdr(req, "Set-Cookie", ck);
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_auth_password(httpd_req_t *req)
{
    AUTH_GUARD_POLICY(req, AUTH_POLICY_SESSION_ONLY);
    no_store(req);
    auth_json_t a;
    if (!auth_json_read(req, &a)) {
        return ESP_OK;
    }
    const char *cur = json_str(a.j, "current"), *neu = json_str(a.j, "new");
    esp_err_t r;
    if (!cur || !neu) {
        r = send_error(req, "400 Bad Request", "current and new required");
    } else {
        uint32_t wait = 0;
        auth_err_t e = auth_service_change_password(cur, strlen(cur), neu, strlen(neu), client_ip(req), &wait);
        if (e == AUTH_OK) {
            char ck[96];
            if (auth_cookie_clear_str(ck, sizeof(ck))) {
                httpd_resp_set_hdr(req, "Set-Cookie", ck);   /* every session, this one included, is gone: log in again */
            }
            r = send_json(req, "200 OK", "{\"ok\":true,\"relogin\":true}");
        } else if (e == AUTH_E_WAIT) {
            r = send_wait(req, wait);
        } else if (e == AUTH_E_BADPW) {
            r = send_error(req, "403 Forbidden", "現在のパスワードが違います");
        } else {
            r = send_pw_error(req, e);
        }
    }
    auth_json_free(&a);
    return r;
}

static esp_err_t h_auth_tokens_list(httpd_req_t *req)
{
    AUTH_GUARD_POLICY(req, AUTH_POLICY_SESSION_ONLY);
    no_store(req);
    auth_token_info_t list[AUTH_MAX_TOKENS];
    int n = auth_service_token_list(list, AUTH_MAX_TOKENS);
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "id", list[i].id);
        cJSON_AddStringToObject(o, "name", list[i].name);
        cJSON_AddNumberToObject(o, "created", list[i].created);        /* unix s, 0 = unknown */
        cJSON_AddNumberToObject(o, "last_used", list[i].last_used);    /* unix s, 0 = not since boot */
        cJSON_AddItemToArray(arr, o);
    }
    return send_cjson(req, arr);
}

static esp_err_t h_auth_tokens_create(httpd_req_t *req)
{
    AUTH_GUARD_POLICY(req, AUTH_POLICY_SESSION_ONLY);
    no_store(req);
    auth_json_t a;
    if (!auth_json_read(req, &a)) {
        return ESP_OK;
    }
    const char *name = json_str(a.j, "name");
    esp_err_t r;
    if (!name) {
        r = send_error(req, "400 Bad Request", "name required");
    } else {
        take_clock_hint(a.j);
        char tok[AUTH_TOKEN_STR_LEN + 1];
        uint32_t id = 0;
        auth_err_t e = auth_service_token_create(name, strlen(name), tok, &id);
        if (e == AUTH_OK) {
            cJSON *j = cJSON_CreateObject();
            cJSON_AddNumberToObject(j, "id", id);
            cJSON_AddStringToObject(j, "name", name);
            cJSON_AddStringToObject(j, "token", tok);   /* shown once: only its hash is stored */
            char *t = cJSON_PrintUnformatted(j);
            r = send_json(req, "200 OK", t ? t : "{}");
            if (t) {
                auth_wipe(t, strlen(t));
            }
            free(t);
            cJSON_Delete(j);
        } else if (e == AUTH_E_NAME) {
            r = send_error(req, "400 Bad Request", "名前は 1〜32 バイトの文字列にしてください（制御文字は不可）");
        } else if (e == AUTH_E_FULL) {
            r = send_error(req, "409 Conflict", "トークンは最大 8 個までです。不要なものを無効化してください");
        } else {
            r = send_error(req, "503 Service Unavailable", "API トークンを保存できませんでした。" NVS_KEEP_ADVICE);
        }
        auth_wipe(tok, sizeof(tok));
    }
    auth_json_free(&a);
    return r;
}

static esp_err_t h_auth_tokens_delete(httpd_req_t *req)
{
    AUTH_GUARD_POLICY(req, AUTH_POLICY_SESSION_ONLY);
    no_store(req);
    const char *prefix = "/api/auth/tokens/";
    char *end = NULL;
    unsigned long id = strncmp(req->uri, prefix, strlen(prefix)) == 0 ? strtoul(req->uri + strlen(prefix), &end, 10) : 0;
    if (!end || end == req->uri + strlen(prefix) || (*end != 0 && *end != '?') || id == 0 || id > 0xFFFFFFFFul) {
        return send_error(req, "400 Bad Request", "invalid token id");
    }
    auth_err_t e = auth_service_token_revoke((uint32_t)id);
    if (e == AUTH_E_NOTFOUND) {
        return send_error(req, "404 Not Found", "no such token");
    }
    if (e != AUTH_OK) {
        return send_error(req, "503 Service Unavailable", "API トークンの無効化を保存できませんでした。" NVS_KEEP_ADVICE);
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

/* ---- services: /api/services (secrets never leave the device: only booleans, the client_id and the last error) ---- */

#define REQUIRE_SERVICES(req) \
    do { if (!services_available()) return send_error((req), "503 Service Unavailable", "services unavailable"); } while (0)
#define SERVICE_FINISH_WAIT_MS 14000   /* token exchange on the actions worker (TLS to the provider). A 504 means the attempt was abandoned
                                           (the worker will not save it); if saving had begun, services_auth_finish returns its real result */

/* GET /api/services -> [ {id, name, auth, setup_help, redirect_uri, ops:[...], modes:[...], status:{...}} ] (the Web UI builds its
 * action / dial forms and the 連携 tab from this; adding a service needs no UI change) */
static esp_err_t h_services_list(httpd_req_t *req)
{
    AUTH_GUARD(req);
    no_store(req);      /* docs/AUTH.md: protected reads are never cached */
    REQUIRE_SERVICES(req);
    return send_cjson(req, services_list_json());
}

/* Parse a small JSON body {"<key>": "<string>"}; returns a copy of the string (free()) or NULL after sending the error. */
static char *body_string(httpd_req_t *req, const char *key, size_t max_body)
{
    webui_read_result_t rr;
    char *body = read_body(req, max_body, NULL, &rr);
    if (!body) {
        body_failed(req, rr, "empty, oversized or unreadable body");
        return NULL;
    }
    char perr[64] = "";
    cJSON *j = config_json_parse_limited(body, perr, sizeof(perr));
    free(body);
    if (!j) {
        send_error(req, "400 Bad Request", perr);
        return NULL;
    }
    const cJSON *v = cJSON_GetObjectItem(j, key);
    char *s = cJSON_IsString(v) ? strdup(v->valuestring) : NULL;
    cJSON_Delete(j);
    if (!s) {
        send_error(req, "400 Bad Request", "string field missing");
        return NULL;
    }
    return s;
}

/* POST /api/services/<id>/client       {"client_id":"..."} ("" clears it; a different id drops the link)
 * POST /api/services/<id>/auth/start   -> {"url": "https://.../authorize?..."}
 * POST /api/services/<id>/auth/finish  {"input": "<pasted redirect URL or code>"}
 * POST /api/services/<id>/unlink */
static esp_err_t h_services_post(httpd_req_t *req)
{
    AUTH_GUARD(req);    /* session or API token; includes the CSRF rule for this mutating request */
    REQUIRE_SERVICES(req);
    char path[96];
    strlcpy(path, req->uri, sizeof(path));
    char *q = strchr(path, '?');
    if (q) {
        *q = 0;
    }
    static const char PFX[] = "/api/services/";
    if (strncmp(path, PFX, sizeof(PFX) - 1) != 0) {
        return send_error(req, "404 Not Found", "not found");
    }
    char *id = path + sizeof(PFX) - 1;
    char *what = strchr(id, '/');
    if (!what) {
        return send_error(req, "404 Not Found", "not found");
    }
    *what++ = 0;
    const svc_service_t *s = svc_find(id);
    if (!s) {
        return send_error(req, "404 Not Found", "unknown service");
    }
    char err[256] = "";
    if (!strcmp(what, "client")) {
        char *cid = body_string(req, "client_id", 256);
        if (!cid) {
            return ESP_OK;
        }
        esp_err_t r = services_set_client_id(s, cid, err, sizeof(err));
        free(cid);
        if (r == ESP_ERR_INVALID_ARG || r == ESP_ERR_INVALID_STATE) {
            return send_error(req, "400 Bad Request", err[0] ? err : "this service has no client id");
        }
        if (r != ESP_OK) {
            return send_error(req, "500 Internal Server Error", err[0] ? err : "save failed");
        }
        return send_json(req, "200 OK", "{\"ok\":true}");
    }
    if (!strcmp(what, "auth/start")) {
        char url[768];
        esp_err_t r = services_auth_start(s, url, sizeof(url), err, sizeof(err));
        if (r == ESP_ERR_INVALID_STATE) {
            return send_error(req, "409 Conflict", err[0] ? err : "not available for this service");
        }
        if (r != ESP_OK) {
            return send_error(req, "500 Internal Server Error", err[0] ? err : "failed");
        }
        cJSON *j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "url", url);
        return send_cjson(req, j);
    }
    if (!strcmp(what, "auth/finish")) {
        char *in = body_string(req, "input", 2048);
        if (!in) {
            return ESP_OK;
        }
        esp_err_t r = services_auth_finish(s, in, SERVICE_FINISH_WAIT_MS, err, sizeof(err));
        memset(in, 0, strlen(in));   /* holds the one-time authorization code */
        free(in);
        if (r == ESP_OK) {
            return send_json(req, "200 OK", "{\"ok\":true}");
        }
        if (r == ESP_ERR_TIMEOUT) {
            return send_error(req, "504 Gateway Timeout", err[0] ? err : "timeout");
        }
        if (r == ESP_ERR_NO_MEM) {
            return send_error(req, "503 Service Unavailable", "action queue is full, retry later");
        }
        return send_error(req, r == ESP_ERR_INVALID_ARG || r == ESP_ERR_INVALID_STATE ? "400 Bad Request" : "502 Bad Gateway",
                          err[0] ? err : esp_err_to_name(r));
    }
    if (!strcmp(what, "unlink")) {
        if (services_unlink(s) != ESP_OK) {
            return send_error(req, "500 Internal Server Error", "連携は止めましたが、解除を本体に保存できませんでした。再起動すると連携が戻るので、もう一度「連携を解除」を押してください");
        }
        return send_json(req, "200 OK", "{\"ok\":true}");
    }
    return send_error(req, "404 Not Found", "not found");
}

/* ---- settings backup / restore support (docs/BACKUP.md) ----
 * The Web UI assembles the backup file itself from the existing APIs (config, scripts, icons). What lives only on the device are the
 * integration credentials, and the browser cannot encrypt them (plain HTTP: no crypto.subtle), so these endpoints do it:
 *   POST /api/config/validate        <config JSON>  -> 200 {"ok":true} | 400 {"error"}      (dry run of PUT /api/config)
 *   POST /api/config/prepare         -> 200 {"ok":true} | 409 {"error"}: keep the config.json that a save would replace, or say why it
 *                                    would be refused; called before the other parts of a restore are written
 *   POST /api/config/reset           {"confirm":"RESET"} -> config = firmware default (icons, scripts, credentials untouched)
 *   POST /api/backup/secrets         {"encrypt":bool,"passphrase":"..."} -> plain or encrypted envelope (backup.h)
 *   POST /api/backup/secrets/import  {"secrets":<envelope>,"passphrase":"...","dry_run":bool} -> per-service results
 * All need a login / token and the CSRF header. Passphrases and credentials are never logged; request bodies are wiped after use. */

#define BACKUP_BODY_MAX 8192

/* Read + parse a small JSON object body. The raw text is wiped (it may hold a passphrase / credentials). NULL after an error answer. */
static cJSON *read_json_secret_body(httpd_req_t *req, size_t max)
{
    webui_read_result_t rr;
    size_t n = 0;
    char *body = read_body(req, max, &n, &rr);
    if (!body) {
        body_failed(req, rr, "empty, oversized or unreadable body");
        return NULL;
    }
    char perr[64] = "";
    cJSON *j = config_json_parse_limited(body, perr, sizeof(perr));
    memset(body, 0, n);
    free(body);
    if (!j || !cJSON_IsObject(j)) {
        cJSON_Delete(j);
        send_error(req, "400 Bad Request", perr[0] ? perr : "JSON object expected");
        return NULL;
    }
    return j;
}

static esp_err_t send_cjson_wiped(httpd_req_t *req, cJSON *j)
{
    char *t = cJSON_PrintUnformatted(j);
    esp_err_t r = send_json(req, "200 OK", t ? t : "{}");
    if (t) {
        bk_wipe(t, strlen(t));
    }
    free(t);
    cJSON_Delete(j);
    return r;
}

static esp_err_t h_config_validate(httpd_req_t *req)
{
    AUTH_GUARD(req);
    webui_read_result_t rr;
    char *body = read_body(req, JSON_MAX_BODY, NULL, &rr);
    if (!body) {
        return body_failed(req, rr, "empty, oversized or unreadable body");
    }
    char err[128] = "";
    esp_err_t r = config_check_text(body, err, sizeof(err));
    free(body);
    if (r == ESP_ERR_NO_MEM) {
        return send_error(req, "503 Service Unavailable", "out of memory");
    }
    if (r != ESP_OK) {
        return send_error(req, "400 Bad Request", err[0] ? err : "invalid config");
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_config_prepare(httpd_req_t *req)
{
    AUTH_GUARD(req);
    char err[256] = "";
    esp_err_t r = config_prepare_save(err, sizeof(err));
    if (r != ESP_OK) {
        return send_error(req, "409 Conflict", err[0] ? err : "the current config cannot be kept");
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_config_reset(httpd_req_t *req)
{
    AUTH_GUARD(req);
    cJSON *j = read_json_secret_body(req, 64);
    if (!j) {
        return ESP_OK;
    }
    const cJSON *c = cJSON_GetObjectItem(j, "confirm");
    bool ok = cJSON_IsString(c) && strcmp(c->valuestring, "RESET") == 0;
    cJSON_Delete(j);
    if (!ok) {
        return send_error(req, "400 Bad Request", "body must be {\"confirm\":\"RESET\"}");
    }
    char err[256] = "";
    esp_err_t r = config_reset_to_default(client_time(req), err, sizeof(err));
    if (r != ESP_OK) {
        return send_error(req, r == ESP_ERR_INVALID_STATE ? "409 Conflict" : "500 Internal Server Error", err[0] ? err : "reset failed");
    }
    return send_saved(req);
}

static esp_err_t h_backup_secrets(httpd_req_t *req)
{
    AUTH_GUARD(req);
    no_store(req);
    REQUIRE_SERVICES(req);
    cJSON *j = read_json_secret_body(req, 1024);
    if (!j) {
        return ESP_OK;
    }
    const cJSON *enc = cJSON_GetObjectItem(j, "encrypt");
    const cJSON *pw = cJSON_GetObjectItem(j, "passphrase");
    if (!cJSON_IsBool(enc) || (pw && !cJSON_IsString(pw))) {
        cJSON_Delete(j);
        return send_error(req, "400 Bad Request", "{\"encrypt\":true|false,\"passphrase\":\"...\"} expected");
    }
    bool encrypt = cJSON_IsTrue(enc);
    char err[160] = "";
    if (encrypt && bk_passphrase_check(pw ? pw->valuestring : NULL, err, sizeof(err)) != BK_OK) {
        cJSON_Delete(j);
        return send_error(req, "400 Bad Request", err);
    }
    bk_secret_t *v = calloc(BK_MAX_SERVICES, sizeof(*v));
    if (!v) {
        cJSON_Delete(j);
        return send_error(req, "503 Service Unavailable", "out of memory");
    }
    size_t n = 0;
    for (int i = 0; i < svc_count() && n < BK_MAX_SERVICES; i++) {
        const svc_service_t *s = svc_at(i);
        if (services_export_secrets(s, &v[n].sec) == ESP_OK && (v[n].sec.client_id[0] || v[n].sec.refresh_token[0])) {
            strlcpy(v[n].service, s->id, sizeof(v[n].service));
            n++;
        } else {
            bk_wipe(&v[n], sizeof(v[n]));
        }
    }
    int rc = BK_OK;
    cJSON *env = bk_secrets_export(v, n, encrypt ? pw->valuestring : NULL, 0, &rc);   /* encrypting runs PBKDF2: several seconds */
    bk_wipe(v, BK_MAX_SERVICES * sizeof(*v));
    free(v);
    cJSON_Delete(j);   /* holds the passphrase (JSON strings are not wiped: it is only in RAM, and gone with the heap block) */
    if (!env) {
        return send_error(req, rc == BK_E_NOMEM ? "503 Service Unavailable" : "500 Internal Server Error",
                          rc == BK_E_CRYPTO ? "crypto failed (random generator / AES)" : "export failed");
    }
    return send_cjson_wiped(req, env);
}

static esp_err_t h_backup_secrets_import(httpd_req_t *req)
{
    AUTH_GUARD(req);
    no_store(req);
    REQUIRE_SERVICES(req);
    cJSON *j = read_json_secret_body(req, BACKUP_BODY_MAX);
    if (!j) {
        return ESP_OK;
    }
    const cJSON *env = cJSON_GetObjectItem(j, "secrets");
    const cJSON *pw = cJSON_GetObjectItem(j, "passphrase");
    const cJSON *dry = cJSON_GetObjectItem(j, "dry_run");
    if (!cJSON_IsObject(env) || (pw && !cJSON_IsString(pw)) || (dry && !cJSON_IsBool(dry))) {
        cJSON_Delete(j);
        return send_error(req, "400 Bad Request", "{\"secrets\":{...},\"passphrase\":\"...\",\"dry_run\":false} expected");
    }
    bool dry_run = cJSON_IsTrue(dry);
    bk_secret_t *v = calloc(BK_MAX_SERVICES, sizeof(*v));
    if (!v) {
        cJSON_Delete(j);
        return send_error(req, "503 Service Unavailable", "out of memory");
    }
    size_t n = 0;
    char err[160] = "";
    int rc = bk_secrets_import(env, pw ? pw->valuestring : NULL, v, BK_MAX_SERVICES, &n, err, sizeof(err));   /* PBKDF2 when encrypted */
    cJSON_Delete(j);
    if (rc != BK_OK) {
        bk_wipe(v, BK_MAX_SERVICES * sizeof(*v));
        free(v);
        return send_error(req, rc == BK_E_NOMEM ? "503 Service Unavailable" : rc == BK_E_CRYPTO ? "500 Internal Server Error" : "400 Bad Request",
                          err[0] ? err : "invalid secrets");
    }
    cJSON *res = cJSON_CreateObject();
    cJSON *arr = res ? cJSON_AddArrayToObject(res, "results") : NULL;
    bool all_ok = true;
    for (size_t i = 0; arr && i < n; i++) {
        const svc_service_t *s = svc_find(v[i].service);
        const char *status = "ok";
        char msg[256] = "";
        if (!s || s->auth != SVC_AUTH_OAUTH_PKCE) {
            status = "skipped";
            strlcpy(msg, "この本体にこのサービスはありません", sizeof(msg));
        } else if (!dry_run) {
            esp_err_t r = services_import_secrets(s, &v[i].sec, msg, sizeof(msg));
            if (r != ESP_OK) {
                status = "error";
                all_ok = false;
                if (!msg[0]) {
                    strlcpy(msg, "復元に失敗しました", sizeof(msg));
                }
            }
        }
        cJSON *o = cJSON_CreateObject();
        if (o) {
            cJSON_AddStringToObject(o, "service", v[i].service);
            cJSON_AddStringToObject(o, "name", s ? s->name : v[i].service);
            cJSON_AddStringToObject(o, "status", status);
            cJSON_AddStringToObject(o, "message", msg);
            cJSON_AddItemToArray(arr, o);
        }
    }
    bk_wipe(v, BK_MAX_SERVICES * sizeof(*v));
    free(v);
    if (!res || !arr) {
        cJSON_Delete(res);
        return send_error(req, "503 Service Unavailable", "out of memory");
    }
    cJSON_AddBoolToObject(res, "ok", all_ok);
    cJSON_AddBoolToObject(res, "dry_run", dry_run);
    return send_cjson(req, res);
}

esp_err_t webui_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 16384; /* JSON depth is capped at CONFIG_JSON_MAX_DEPTH before parsing; the font probe runs LVGL/stb_truetype here */
    cfg.max_uri_handlers = 56;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 10;

    s_data_id = esp_random();
    httpd_handle_t srv = NULL;
    esp_err_t err = httpd_start(&srv, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start: %s", esp_err_to_name(err));
        return err;
    }
    const httpd_uri_t uris[] = {
        { .uri = "/",                   .method = HTTP_GET,    .handler = h_index },
        { .uri = "/icons.js",           .method = HTTP_GET,    .handler = h_icons_js },
        { .uri = "/api/health",         .method = HTTP_GET,    .handler = h_health },
        { .uri = "/api/auth/status",    .method = HTTP_GET,    .handler = h_auth_status },
        { .uri = "/api/auth/setup",     .method = HTTP_POST,   .handler = h_auth_setup },
        { .uri = "/api/auth/login",     .method = HTTP_POST,   .handler = h_auth_login },
        { .uri = "/api/auth/logout",    .method = HTTP_POST,   .handler = h_auth_logout },
        { .uri = "/api/auth/password",  .method = HTTP_POST,   .handler = h_auth_password },
        { .uri = "/api/auth/tokens",    .method = HTTP_GET,    .handler = h_auth_tokens_list },
        { .uri = "/api/auth/tokens",    .method = HTTP_POST,   .handler = h_auth_tokens_create },
        { .uri = "/api/auth/tokens/*",  .method = HTTP_DELETE, .handler = h_auth_tokens_delete },
        { .uri = "/api/auth/settings",  .method = HTTP_PUT,    .handler = h_auth_settings },
        { .uri = "/api/config",         .method = HTTP_GET,    .handler = h_get_config },
        { .uri = "/api/config",         .method = HTTP_PUT,    .handler = h_put_config },
        { .uri = "/api/config/history",   .method = HTTP_GET,  .handler = h_list_history },
        { .uri = "/api/config/history/*", .method = HTTP_GET,  .handler = h_get_history },
        { .uri = "/api/config/history/*", .method = HTTP_POST, .handler = h_restore_history },
        { .uri = "/api/crashes",          .method = HTTP_GET,  .handler = h_list_crashes },
        { .uri = "/api/crashes/*",        .method = HTTP_GET,  .handler = h_get_crash },
        { .uri = "/api/config/validate", .method = HTTP_POST,  .handler = h_config_validate },
        { .uri = "/api/config/prepare", .method = HTTP_POST,   .handler = h_config_prepare },
        { .uri = "/api/config/reset",   .method = HTTP_POST,   .handler = h_config_reset },
        { .uri = "/api/backup/secrets", .method = HTTP_POST,   .handler = h_backup_secrets },
        { .uri = "/api/backup/secrets/import", .method = HTTP_POST, .handler = h_backup_secrets_import },
        { .uri = "/api/state",          .method = HTTP_GET,    .handler = h_state },
        { .uri = "/api/icons",          .method = HTTP_GET,    .handler = h_list_icons },
        { .uri = "/api/icons/*",        .method = HTTP_GET,    .handler = h_get_icon },
        { .uri = "/api/icons/*",        .method = HTTP_POST,   .handler = h_post_icon },
        { .uri = "/api/icons/*",        .method = HTTP_DELETE, .handler = h_delete_icon },
        { .uri = "/api/fonts/label.ttf", .method = HTTP_GET,    .handler = h_get_font_info },
        { .uri = "/api/fonts/label.ttf", .method = HTTP_POST,   .handler = h_post_font },
        { .uri = "/api/fonts/label.ttf", .method = HTTP_DELETE, .handler = h_delete_font },
        { .uri = "/api/actions/test",   .method = HTTP_POST,   .handler = h_test_action },
        { .uri = "/api/press",          .method = HTTP_POST,   .handler = h_press },
        { .uri = "/api/storage/format", .method = HTTP_POST,   .handler = h_storage_format },
        { .uri = "/api/pc",             .method = HTTP_GET,    .handler = h_pc_status },
        { .uri = "/api/pc",             .method = HTTP_DELETE, .handler = h_pc_unpair },
        { .uri = "/api/pc/discover",    .method = HTTP_GET,    .handler = h_pc_discover },
        { .uri = "/api/pc/pair",        .method = HTTP_POST,   .handler = h_pc_pair },
        /* specific script URIs first: the wildcard below would also match them */
        { .uri = "/api/scripts",        .method = HTTP_GET,    .handler = h_list_scripts },
        { .uri = "/api/scripts/reload", .method = HTTP_POST,   .handler = h_reload_scripts },
        { .uri = "/api/scripts/log",    .method = HTTP_GET,    .handler = h_script_log },
        { .uri = "/api/scripts/safe_mode/clear", .method = HTTP_POST, .handler = h_clear_safe_mode },
        { .uri = "/api/scripts/*",      .method = HTTP_GET,    .handler = h_get_script },
        { .uri = "/api/scripts/*",      .method = HTTP_PUT,    .handler = h_put_script },
        { .uri = "/api/scripts/*",      .method = HTTP_DELETE, .handler = h_delete_script },
        { .uri = "/api/services",       .method = HTTP_GET,    .handler = h_services_list },
        { .uri = "/api/services/*",     .method = HTTP_POST,   .handler = h_services_post },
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
