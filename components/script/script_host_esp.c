/* ESP32 implementation of script_host_t: bridges the Berry modules to config overlays, loupedeck, actions. */
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "actions.h"
#include "config.h"
#include "loupedeck.h"
#include "script.h"
#include "script_priv.h"

/* Marks a native call as in progress: the supervisor allows blocking natives (net.http) a longer grace period. */
#define NATIVE(expr) ({ script_native_enter(); __typeof__(expr) _r = (expr); script_native_leave(); _r; })

static int h_label(int page, int key, const char *text)
{
    esp_err_t e = NATIVE(config_overlay_key_label(page, key, text));
    if (e == ESP_OK) {
        script_mark_dirty();
    }
    return e == ESP_OK ? 0 : -1;
}

static int h_bg(int page, int key, uint8_t r, uint8_t g, uint8_t b)
{
    esp_err_t e = NATIVE(config_overlay_key_bg(page, key, r, g, b));
    if (e == ESP_OK) {
        script_mark_dirty();
    }
    return e == ESP_OK ? 0 : -1;
}

static int h_redraw(int key)
{
    (void)key; /* redraw_all() only touches keys whose render signature changed, so one request covers any key */
    script_clear_dirty();
    if (config_request_redraw() != ESP_OK) {
        script_mark_dirty();   /* event queue full: the script task retries shortly (script_task.c flush_dirty) */
    }
    return 0;
}

static int h_button_color(int id, uint8_t r, uint8_t g, uint8_t b)
{
    esp_err_t e = NATIVE(config_overlay_button_color(id, r, g, b));
    if (e == ESP_OK) {
        script_mark_dirty();
    }
    return e == ESP_OK ? 0 : -1;
}

static int h_vibrate(int pattern)
{
    return NATIVE(ld_vibrate((uint8_t)pattern)) == ESP_OK ? 0 : -1;
}

static int h_page_index(int idx) { return NATIVE(config_set_active_page(idx)) == ESP_OK ? 0 : -1; }
static int h_page_name(const char *n) { return NATIVE(config_set_active_page_by_name(n)) == ESP_OK ? 0 : -1; }

static int h_brightness(int level)
{
    esp_err_t e = NATIVE(config_overlay_brightness(level));
    if (e == ESP_OK) {
        script_mark_dirty();
    }
    return e == ESP_OK ? 0 : -1;
}

static void h_log(const char *line) { script_native_enter(); script_log_line(line); script_native_leave(); }

static esp_http_client_method_t method_of(const char *m)
{
    if (!strcasecmp(m, "GET")) return HTTP_METHOD_GET;
    if (!strcasecmp(m, "POST")) return HTTP_METHOD_POST;
    if (!strcasecmp(m, "PUT")) return HTTP_METHOD_PUT;
    if (!strcasecmp(m, "PATCH")) return HTTP_METHOD_PATCH;
    if (!strcasecmp(m, "DELETE")) return HTTP_METHOD_DELETE;
    if (!strcasecmp(m, "HEAD")) return HTTP_METHOD_HEAD;
    return HTTP_METHOD_MAX;
}

/* Milliseconds left of the whole request (never < 1), or 0 when the deadline has passed. */
static int remaining_ms(int64_t deadline_us)
{
    int64_t left = (deadline_us - esp_timer_get_time()) / 1000;
    return left <= 0 ? 0 : (left > 0x7fffffff ? 0x7fffffff : (int)left);
}

/* Blocking, on the script task (never on the actions worker, so no cross-task deadlock is possible).
 * rq->timeout_ms bounds the WHOLE request (connect, send, headers and every body read; only the DNS lookup is outside
 * it): before each phase the socket timeout is set to what is left of it. Any transport failure -- connect, send,
 * header or body read error, a body cut short of its Content-Length, out of memory, deadline -- returns -1 with
 * status 0 and an error text. A complete non-2xx answer is a normal result (return 0, its status). A body longer than
 * SCRIPT_HTTP_MAX_BODY is truncated by design and is not an error. */
static int h_http(const script_http_req_t *rq, script_http_res_t *rs)
{
    script_native_enter();
    int ret = -1;
    char *buf = NULL;
    esp_http_client_method_t m = method_of(rq->method);
    if (m == HTTP_METHOD_MAX || (strncmp(rq->url, "http://", 7) && strncmp(rq->url, "https://", 8))) {
        strlcpy(rs->error, "bad method or url", sizeof(rs->error));
        goto out;
    }
    const int64_t deadline = esp_timer_get_time() + (int64_t)rq->timeout_ms * 1000;
    esp_http_client_config_t cfg = { .url = rq->url, .method = m, .timeout_ms = rq->timeout_ms, .buffer_size = 1024 };
    if (!strncmp(rq->url, "https://", 8)) {
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
    }
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        strlcpy(rs->error, "out of memory", sizeof(rs->error));
        goto out;
    }
    for (int i = 0; i < rq->n_headers; i++) {
        esp_http_client_set_header(c, rq->hdr[i][0], rq->hdr[i][1]);
    }
    int blen = rq->body ? (int)strlen(rq->body) : 0;
    const char *fail = NULL;
    esp_err_t e = ESP_OK;
    int left = remaining_ms(deadline);
    if (!left) {
        fail = "timeout";
    } else {
        esp_http_client_set_timeout_ms(c, left);
        e = esp_http_client_open(c, blen);
        if (e == ESP_OK && blen && esp_http_client_write(c, rq->body, blen) != blen) {
            e = ESP_FAIL;
        }
        if (e != ESP_OK) {
            fail = esp_err_to_name(e);
        }
    }
    if (!fail) {
        left = remaining_ms(deadline);
        if (!left) {
            fail = "timeout";
        } else {
            esp_http_client_set_timeout_ms(c, left);
            if (esp_http_client_fetch_headers(c) < 0) {
                fail = "no response headers";
            }
        }
    }
    int status = fail ? 0 : esp_http_client_get_status_code(c);
    size_t n = 0;
    if (!fail) {
        buf = malloc(SCRIPT_HTTP_MAX_BODY + 1);
        if (!buf) {
            fail = "out of memory";
        }
    }
    bool body_expected = !fail && m != HTTP_METHOD_HEAD && status != 204 && status != 304 && status >= 200;
    while (!fail && body_expected && n < SCRIPT_HTTP_MAX_BODY) {
        left = remaining_ms(deadline);
        if (!left) {
            fail = "timeout";
            break;
        }
        esp_http_client_set_timeout_ms(c, left);
        int r = esp_http_client_read(c, buf + n, (int)(SCRIPT_HTTP_MAX_BODY - n));
        if (r < 0) {
            fail = r == -ESP_ERR_HTTP_EAGAIN ? "timeout" : "read error";
        } else if (r == 0) {
            if (!esp_http_client_is_complete_data_received(c)) {
                fail = "connection closed before the whole body arrived";
            }
            break;
        } else {
            n += (size_t)r;
        }
    }
    if (fail) {
        strlcpy(rs->error, fail, sizeof(rs->error));
        free(buf);
        buf = NULL;
    } else {
        buf[n] = 0;
        rs->status = status;
        rs->body = buf;
        rs->len = n;
        buf = NULL;
        ret = 0;
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
out:
    script_native_leave();
    return ret;
}

static int h_mqtt(const char *topic, const char *payload, int qos, bool retain)
{
    return NATIVE(actions_mqtt_publish(topic, payload, qos, retain)) == ESP_OK ? 0 : -1;
}

static int h_wol(const char *mac, const char *bc)
{
    return NATIVE(actions_wol_send(mac, bc)) == ESP_OK ? 0 : -1;
}

static int h_read_script(const char *name, char **buf, size_t *len)
{
    char fn[40];
    snprintf(fn, sizeof(fn), "%s.be", name);
    return NATIVE(script_store_read(fn, buf, len)) == ESP_OK ? 0 : -1;
}

static void h_set_tick(int ms) { script_set_tick_ms(ms); }
static uint32_t h_now(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

const script_host_t SCRIPT_ESP_HOST = {
    .label = h_label, .bg = h_bg, .redraw = h_redraw, .button_color = h_button_color, .vibrate = h_vibrate,
    .page_index = h_page_index, .page_name = h_page_name, .brightness = h_brightness, .log = h_log,
    .http = h_http, .mqtt = h_mqtt, .wol = h_wol, .read_script = h_read_script, .set_tick = h_set_tick, .now_ms = h_now,
};
