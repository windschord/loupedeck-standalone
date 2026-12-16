/*
 * Native Berry modules `ld` (device) and `net` (network). Both are available as globals and via `import`.
 * They only call into the script_host_t interface, so they also run in the host-side smoke test.
 */
#include <stdlib.h>
#include <string.h>
#include "berry.h"
#include "script_vm.h"

#define H (script_vm_host())

static bool parse_color(const char *s, uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (!s) {
        return false;
    }
    if (*s == '#') {
        s++;
    }
    if (strlen(s) != 6) {
        return false;
    }
    unsigned v = 0;
    for (int i = 0; i < 6; i++) {
        char c = s[i];
        unsigned d = (c >= '0' && c <= '9') ? (unsigned)(c - '0')
                   : (c >= 'a' && c <= 'f') ? (unsigned)(c - 'a' + 10)
                   : (c >= 'A' && c <= 'F') ? (unsigned)(c - 'A' + 10) : 99u;
        if (d > 15) {
            return false;
        }
        v = (v << 4) | d;
    }
    *r = (uint8_t)(v >> 16);
    *g = (uint8_t)(v >> 8);
    *b = (uint8_t)v;
    return true;
}

static int arg_int(bvm *vm, int idx, const char *what)
{
    if (!be_isnumber(vm, idx)) {
        be_raise(vm, "type_error", what);
    }
    return (int)be_toint(vm, idx);
}

static const char *arg_str(bvm *vm, int idx, const char *what)
{
    if (!be_isstring(vm, idx)) {
        be_raise(vm, "type_error", what);
    }
    return be_tostring(vm, idx);
}

static int ret_bool(bvm *vm, bool v)
{
    be_pushbool(vm, v);
    be_return(vm);
}

/* ---------------------------------------------------------------- ld */

/* ld.label(key, text [, page]) : non-persistent overlay over the configured label */
static int m_label(bvm *vm)
{
    int key = arg_int(vm, 1, "ld.label: key must be an int");
    const char *text = be_isnil(vm, 2) ? "" : be_tostring(vm, 2);
    int page = be_top(vm) >= 3 && be_isnumber(vm, 3) ? (int)be_toint(vm, 3) : -1;
    return ret_bool(vm, H->label(page, key, text) == 0);
}

/* ld.bg(key, "#RRGGBB" [, page]) */
static int m_bg(bvm *vm)
{
    int key = arg_int(vm, 1, "ld.bg: key must be an int");
    uint8_t r, g, b;
    if (!parse_color(arg_str(vm, 2, "ld.bg: color must be \"#RRGGBB\""), &r, &g, &b)) {
        be_raise(vm, "value_error", "ld.bg: color must be \"#RRGGBB\"");
    }
    int page = be_top(vm) >= 3 && be_isnumber(vm, 3) ? (int)be_toint(vm, 3) : -1;
    return ret_bool(vm, H->bg(page, key, r, g, b) == 0);
}

/* ld.redraw([key]) */
static int m_redraw(bvm *vm)
{
    int key = be_top(vm) >= 1 && be_isnumber(vm, 1) ? (int)be_toint(vm, 1) : -1;
    return ret_bool(vm, H->redraw(key) == 0);
}

/* ld.button_color(id, "#RRGGBB") : id 0..7 */
static int m_button_color(bvm *vm)
{
    int id = arg_int(vm, 1, "ld.button_color: id must be an int");
    uint8_t r, g, b;
    if (!parse_color(arg_str(vm, 2, "ld.button_color: color must be \"#RRGGBB\""), &r, &g, &b)) {
        be_raise(vm, "value_error", "ld.button_color: color must be \"#RRGGBB\"");
    }
    return ret_bool(vm, H->button_color(id, r, g, b) == 0);
}

static int m_vibrate(bvm *vm)
{
    return ret_bool(vm, H->vibrate(arg_int(vm, 1, "ld.vibrate: pattern must be an int")) == 0);
}

/* ld.page(index_or_name) */
static int m_page(bvm *vm)
{
    if (be_isstring(vm, 1)) {
        return ret_bool(vm, H->page_name(be_tostring(vm, 1)) == 0);
    }
    return ret_bool(vm, H->page_index(arg_int(vm, 1, "ld.page: index or name expected")) == 0);
}

static int m_brightness(bvm *vm)
{
    return ret_bool(vm, H->brightness(arg_int(vm, 1, "ld.brightness: 0..10")) == 0);
}

static int m_log(bvm *vm)
{
    const char *s = be_top(vm) >= 1 ? be_tostring(vm, 1) : "";
    H->log(s ? s : "");
    be_return_nil(vm);
}

/* ld.tick(ms) : period of on_tick(); 0 disables */
static int m_tick(bvm *vm)
{
    H->set_tick(arg_int(vm, 1, "ld.tick: ms must be an int"));
    be_return_nil(vm);
}

static int m_millis(bvm *vm)
{
    be_pushint(vm, (bint)H->now_ms());
    be_return(vm);
}

/* ld.include("name") : load /data/scripts/name.be into this VM (name without extension) */
static int m_include(bvm *vm)
{
    const char *name = arg_str(vm, 1, "ld.include: name expected");
    char *src = NULL;
    size_t len = 0;
    if (H->read_script(name, &src, &len) != 0) {
        be_raise(vm, "io_error", "ld.include: script not found");
    }
    int r = be_loadbuffer(vm, name, src, len);
    free(src);
    if (r == 0) {
        r = be_pcall(vm, 0);
    }
    if (r != 0) {
        be_raise(vm, "include_error", "ld.include: failed (see log)");
    }
    be_return_nil(vm);
}

static const bntvmodobj ld_attrs[] = {
    be_native_module_function("label", m_label),
    be_native_module_function("bg", m_bg),
    be_native_module_function("redraw", m_redraw),
    be_native_module_function("button_color", m_button_color),
    be_native_module_function("vibrate", m_vibrate),
    be_native_module_function("page", m_page),
    be_native_module_function("brightness", m_brightness),
    be_native_module_function("log", m_log),
    be_native_module_function("tick", m_tick),
    be_native_module_function("millis", m_millis),
    be_native_module_function("include", m_include),
};

const bntvmodule be_native_module_ld = {
    "ld", ld_attrs, sizeof(ld_attrs) / sizeof(ld_attrs[0]), NULL
};

/* ---------------------------------------------------------------- net */

static void map_set_str(bvm *vm, const char *k, const char *v)   /* map at -1 (raw map) */
{
    be_pushstring(vm, k);
    be_pushstring(vm, v);
    be_data_insert(vm, -3);
    be_pop(vm, 2);
}

static void map_set_int(bvm *vm, const char *k, bint v)
{
    be_pushstring(vm, k);
    be_pushint(vm, v);
    be_data_insert(vm, -3);
    be_pop(vm, 2);
}

/*
 * net.http(method, url [, body [, headers_map [, timeout_ms]]])
 *   -> {"status": int, "body": str}  (status 0 and "error": str on transport failure)
 * Runs synchronously on the script task; the time spent does not count against the VM budget.
 */
static int m_http(bvm *vm)
{
    script_http_req_t req;
    memset(&req, 0, sizeof(req));
    req.method = arg_str(vm, 1, "net.http: method expected");
    req.url = arg_str(vm, 2, "net.http: url expected");
    req.body = be_top(vm) >= 3 && be_isstring(vm, 3) ? be_tostring(vm, 3) : NULL;
    req.timeout_ms = be_top(vm) >= 5 && be_isnumber(vm, 5) ? (int)be_toint(vm, 5) : 5000;
    if (req.timeout_ms < 100) {
        req.timeout_ms = 100;
    } else if (req.timeout_ms > 15000) {
        req.timeout_ms = 15000;
    }
    if (be_top(vm) >= 4 && be_isinstance(vm, 4) && be_getmember(vm, 4, ".p") && be_ismap(vm, -1)) {
        be_pushiter(vm, -1);
        while (be_iter_hasnext(vm, -2) && req.n_headers < SCRIPT_HTTP_MAX_HEADERS) {
            be_iter_next(vm, -2);   /* pushes key, value above the iterator */
            if (be_isstring(vm, -2) && be_isstring(vm, -1)) {
                req.hdr[req.n_headers][0] = be_tostring(vm, -2);
                req.hdr[req.n_headers][1] = be_tostring(vm, -1);
                req.n_headers++;
            }
            be_pop(vm, 2);
        }
        be_pop(vm, 2); /* iterator + raw map: header strings stay alive via the argument */
    } else if (be_top(vm) >= 4 && be_isinstance(vm, 4)) {
        be_pop(vm, 1);
    }
    script_http_res_t res;
    memset(&res, 0, sizeof(res));
    uint32_t t0 = H->now_ms();
    int r = H->http(&req, &res);
    script_vm_extend_deadline(H->now_ms() - t0);
    if (r != 0 && res.status == 0 && !res.error[0]) {
        strcpy(res.error, "request failed");
    }
    be_newobject(vm, "map");   /* pushes instance, then its raw map (.p) */
    map_set_int(vm, "status", (bint)res.status);
    map_set_str(vm, "body", res.body ? res.body : "");
    if (res.error[0]) {
        map_set_str(vm, "error", res.error);
    }
    free(res.body);
    be_pop(vm, 1);             /* drop raw map, keep instance */
    be_return(vm);
}

/* net.mqtt(topic, payload [, qos [, retain]]) : queued on the shared MQTT client (mqtt.uri in config) */
static int m_mqtt(bvm *vm)
{
    const char *topic = arg_str(vm, 1, "net.mqtt: topic expected");
    const char *payload = be_top(vm) >= 2 && !be_isnil(vm, 2) ? be_tostring(vm, 2) : "";
    int qos = be_top(vm) >= 3 && be_isnumber(vm, 3) ? (int)be_toint(vm, 3) : 0;
    bool retain = be_top(vm) >= 4 && be_isbool(vm, 4) ? be_tobool(vm, 4) : false;
    if (qos < 0 || qos > 2) {
        be_raise(vm, "value_error", "net.mqtt: qos 0..2");
    }
    return ret_bool(vm, H->mqtt(topic, payload, qos, retain) == 0);
}

/* net.wol(mac [, broadcast]) */
static int m_wol(bvm *vm)
{
    const char *mac = arg_str(vm, 1, "net.wol: mac expected");
    const char *bc = be_top(vm) >= 2 && be_isstring(vm, 2) ? be_tostring(vm, 2) : NULL;
    return ret_bool(vm, H->wol(mac, bc) == 0);
}

static const bntvmodobj net_attrs[] = {
    be_native_module_function("http", m_http),
    be_native_module_function("mqtt", m_mqtt),
    be_native_module_function("wol", m_wol),
};

const bntvmodule be_native_module_net = {
    "net", net_attrs, sizeof(net_attrs) / sizeof(net_attrs[0]), NULL
};
