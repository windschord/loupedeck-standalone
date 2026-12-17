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
#include "esp_app_desc.h"
#include "cJSON.h"
#include "config.h"
#include "actions.h"
#include "loupedeck.h"
#include "netif_eth.h"
#include "esp_event.h"
#include "esp_littlefs.h"
#include "render.h"
#include "script.h"
#include "webui.h"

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

/* Read the whole body (<= max) into a malloc'd NUL-terminated buffer. */
static char *read_body(httpd_req_t *req, size_t max, size_t *out_len)
{
    size_t total = req->content_len;
    if (total == 0 || total > max) {
        return NULL;
    }
    char *buf = malloc(total + 1);
    if (!buf) {
        return NULL;
    }
    size_t got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, buf + got, total - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            free(buf);
            return NULL;
        }
        got += r;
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

static esp_err_t h_put_config(httpd_req_t *req)
{
    char *body = read_body(req, JSON_MAX_BODY, NULL);
    if (!body) {
        return send_error(req, "400 Bad Request", "empty, oversized or unreadable body");
    }
    char err[128] = "";
    esp_err_t r = config_set_from_text(body, err, sizeof(err));
    free(body);
    if (r == ESP_ERR_INVALID_ARG) {
        return send_error(req, "400 Bad Request", err);
    }
    if (r != ESP_OK) {
        return send_error(req, "500 Internal Server Error", err[0] ? err : "save failed");
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_state(httpd_req_t *req)
{
    cJSON *j = cJSON_CreateObject();
    char ip[16];
    netif_eth_get_ip(ip, sizeof(ip));
    cJSON_AddStringToObject(j, "ip", ip);
    cJSON_AddStringToObject(j, "version", esp_app_get_description()->version);
    cJSON_AddNumberToObject(j, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(j, "free_heap", (double)esp_get_free_heap_size());
    cJSON_AddNumberToObject(j, "active_page", config_active_page());
    cJSON_AddNumberToObject(j, "page_count", config_page_count());
    cJSON *d = cJSON_AddObjectToObject(j, "loupedeck");
    bool c = ld_is_connected();
    cJSON_AddBoolToObject(d, "connected", c);
    ld_info_t info;
    if (c && ld_get_info(&info) == ESP_OK) {
        cJSON_AddStringToObject(d, "model", info.model);
        cJSON_AddStringToObject(d, "serial", info.serial);
        cJSON_AddStringToObject(d, "firmware", info.version);
    }
    char *t = cJSON_PrintUnformatted(j);
    esp_err_t r = send_json(req, "200 OK", t ? t : "{}");
    free(t);
    cJSON_Delete(j);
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

static esp_err_t h_post_icon(httpd_req_t *req)
{
    char path[96], tmp[104];
    if (!icon_path_from_uri(req, path, sizeof(path), NULL, 0)) {
        return send_error(req, "400 Bad Request", "invalid icon name");
    }
    if (req->content_len != CONFIG_ICON_BYTES) {
        return send_error(req, "400 Bad Request", "body must be exactly 16200 bytes (90x90 RGB565 LE)");
    }
    size_t n = 0;
    char *buf = read_body(req, CONFIG_ICON_BYTES, &n);
    if (!buf || n != CONFIG_ICON_BYTES) {
        free(buf);
        return send_error(req, "400 Bad Request", "could not read body");
    }
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    bool ok = f && fwrite(buf, 1, n, f) == n;
    if (f) {
        ok = (fclose(f) == 0) && ok;
    }
    free(buf);
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return send_error(req, "500 Internal Server Error", "write failed");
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
    FILE *f = fopen(path, "rb");
    if (!f) {
        return send_error(req, "404 Not Found", "no such icon");
    }
    httpd_resp_set_type(req, "application/octet-stream");
    char chunk[1024];
    size_t n;
    esp_err_t r = ESP_OK;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) {
        r = httpd_resp_send_chunk(req, chunk, n);
        if (r != ESP_OK) {
            break;
        }
    }
    fclose(f);
    if (r == ESP_OK) {
        r = httpd_resp_send_chunk(req, NULL, 0);
    }
    return r;
}

static esp_err_t h_delete_icon(httpd_req_t *req)
{
    char path[96];
    if (!icon_path_from_uri(req, path, sizeof(path), NULL, 0)) {
        return send_error(req, "400 Bad Request", "invalid icon name");
    }
    if (unlink(path) != 0) {
        return send_error(req, "404 Not Found", "no such icon");
    }
    request_redraw();
    return send_json(req, "200 OK", "{\"ok\":true}");
}

/* ---- label font: /api/fonts/label.ttf (TrueType, <= CONFIG_FONT_MAX_BYTES) ---- */

/* Keep this much LittleFS free after a font upload so config saves (tmp file + rename) still fit. */
#define FONT_FREE_RESERVE (64 * 1024)

static esp_err_t h_post_font(httpd_req_t *req)
{
    size_t total = req->content_len;
    if (total < 1024 || total > CONFIG_FONT_MAX_BYTES) {
        return send_error(req, "400 Bad Request", "body must be a TTF file of 1KB..3MB");
    }
    size_t fs_total = 0, fs_used = 0;
    if (esp_littlefs_info("littlefs", &fs_total, &fs_used) == ESP_OK && fs_used <= fs_total &&
        total + FONT_FREE_RESERVE > fs_total - fs_used) { /* old font is only freed after the rename */
        return send_error(req, "507 Insufficient Storage", "not enough free flash (64KB must stay free for settings)");
    }
    mkdir(CONFIG_FONT_DIR, 0755);
    const char *tmp = CONFIG_FONT_PATH ".tmp";
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        return send_error(req, "500 Internal Server Error", "cannot open file");
    }
    char *chunk = malloc(2048);
    bool ok = chunk != NULL;
    size_t got = 0;
    uint8_t magic[4] = { 0 };
    while (ok && got < total) {
        int r = httpd_req_recv(req, chunk, total - got < 2048 ? total - got : 2048);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            ok = false;
            break;
        }
        if (got < 4) {
            memcpy(magic + got, chunk, (size_t)r < 4 - got ? (size_t)r : 4 - got);
        }
        ok = fwrite(chunk, 1, r, f) == (size_t)r;
        got += r;
    }
    free(chunk);
    ok = (fclose(f) == 0) && ok;
    /* TrueType (0x00010000 / 'true') or OpenType-CFF ('OTTO', not supported by stb_truetype CFF? accepted by magic only) */
    static const uint8_t ttf1[4] = { 0, 1, 0, 0 };
    if (ok && memcmp(magic, ttf1, 4) != 0 && memcmp(magic, "true", 4) != 0 && memcmp(magic, "OTTO", 4) != 0) {
        unlink(tmp);
        return send_error(req, "400 Bad Request", "not a TrueType/OpenType font");
    }
    if (!ok || rename(tmp, CONFIG_FONT_PATH) != 0) {
        unlink(tmp);
        return send_error(req, "500 Internal Server Error", "write failed (flash full?)");
    }
    request_redraw();
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_delete_font(httpd_req_t *req)
{
    if (unlink(CONFIG_FONT_PATH) != 0) {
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

/* POST /api/actions/test   body: {"action":{...}} or the action object itself */
static esp_err_t h_test_action(httpd_req_t *req)
{
    char *body = read_body(req, 4096, NULL);
    if (!body) {
        return send_error(req, "400 Bad Request", "empty or oversized body");
    }
    cJSON *j = cJSON_Parse(body);
    free(body);
    if (!j) {
        return send_error(req, "400 Bad Request", "JSON parse error");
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
    if (cJSON_IsString(type) && !strcmp(type->valuestring, "script")) {
        /* A script action only queues the call for the script task, so executing it would "succeed" even when the
         * function does not exist or raises. The test waits (bounded) for the real result instead. */
        if (!script_available()) {
            cJSON_Delete(j);
            return send_error(req, "503 Service Unavailable", "scripting unavailable");
        }
        char serr[96];
        r = script_action_test(a, 5000, serr, sizeof(serr));
        cJSON_Delete(j);
        if (r == ESP_OK) {
            return send_json(req, "200 OK", "{\"ok\":true}");
        }
        if (r == ESP_ERR_TIMEOUT) {
            return send_json(req, "202 Accepted",
                             "{\"ok\":true,\"queued\":true,\"message\":\"script is still running; see /api/scripts/log for the result\"}");
        }
        return send_error(req, "502 Bad Gateway", serr[0] ? serr : esp_err_to_name(r));
    }
    r = actions_execute_sync(a);
    cJSON_Delete(j);
    if (r != ESP_OK) {
        return send_error(req, "502 Bad Gateway", esp_err_to_name(r));
    }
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

static esp_err_t send_cjson(httpd_req_t *req, cJSON *j)
{
    char *t = cJSON_PrintUnformatted(j);
    esp_err_t r = send_json(req, "200 OK", t ? t : "{}");
    free(t);
    cJSON_Delete(j);
    return r;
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
    REQUIRE_SCRIPTING(req);
    char name[40];
    if (!script_name_from_uri(req, name, sizeof(name))) {
        return send_error(req, "400 Bad Request", "invalid script name (use [A-Za-z0-9_-]{1,32}.be)");
    }
    size_t n = 0;
    char *body = read_body(req, SCRIPT_MAX_BYTES, &n);
    if (!body) {
        return send_error(req, "400 Bad Request", "empty, oversized (>32KB) or unreadable body");
    }
    esp_err_t r = script_store_write(name, body, n);
    free(body);
    if (r != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "write failed (flash full?)");
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_delete_script(httpd_req_t *req)
{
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

esp_err_t webui_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 10240;
    cfg.max_uri_handlers = 24;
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
        { .uri = "/api/state",          .method = HTTP_GET,    .handler = h_state },
        { .uri = "/api/icons",          .method = HTTP_GET,    .handler = h_list_icons },
        { .uri = "/api/icons/*",        .method = HTTP_GET,    .handler = h_get_icon },
        { .uri = "/api/icons/*",        .method = HTTP_POST,   .handler = h_post_icon },
        { .uri = "/api/icons/*",        .method = HTTP_DELETE, .handler = h_delete_icon },
        { .uri = "/api/fonts/label.ttf", .method = HTTP_GET,    .handler = h_get_font_info },
        { .uri = "/api/fonts/label.ttf", .method = HTTP_POST,   .handler = h_post_font },
        { .uri = "/api/fonts/label.ttf", .method = HTTP_DELETE, .handler = h_delete_font },
        { .uri = "/api/actions/test",   .method = HTTP_POST,   .handler = h_test_action },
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
