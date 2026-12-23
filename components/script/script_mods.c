/*
 * Native Berry modules `ld` (device) and `net` (network). Both are available as globals and via `import`.
 * They only call into the script_host_t interface, so they also run in the host-side smoke test.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "berry.h"
#include "script_data.h"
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

/*
 * Argument validation. Berry hands a native function however many arguments the caller passed; reading an
 * index above be_top() returns stale stack slots (ld.label(3) used to label key 3 with "vibrate"). Every native
 * therefore checks the count first, then the type of each argument, and raises type_error / value_error.
 * `use` is the usage string shown to the script author, e.g. "ld.label(key, text [, page])".
 */
static void check_count(bvm *vm, int min, int max, const char *use)
{
    int n = be_top(vm);
    if (n < min || n > max) {
        be_raise(vm, "type_error", use);
    }
}

static int to_int(bvm *vm, int idx, const char *use)
{
    if (!be_isnumber(vm, idx)) {
        be_raise(vm, "type_error", use);
    }
    bint v = be_toint(vm, idx);
    if (v < INT32_MIN || v > INT32_MAX) {
        be_raise(vm, "value_error", use);
    }
    return (int)v;
}

static const char *to_str(bvm *vm, int idx, const char *use)
{
    if (!be_isstring(vm, idx)) {
        be_raise(vm, "type_error", use);
    }
    return be_tostring(vm, idx);
}

/* optional argument: absent or nil -> default; present -> must have the right type */
static bool present(bvm *vm, int idx)
{
    return be_top(vm) >= idx && !be_isnil(vm, idx);
}

static int opt_int(bvm *vm, int idx, int def, const char *use)
{
    return present(vm, idx) ? to_int(vm, idx, use) : def;
}

static int ret_bool(bvm *vm, bool v)
{
    be_pushbool(vm, v);
    be_return(vm);
}

static void color_arg(bvm *vm, int idx, const char *use, uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (!parse_color(to_str(vm, idx, use), r, g, b)) {
        be_raise(vm, "value_error", use);
    }
}

/* ---------------------------------------------------------------- ld */

/* ld.label(key, text [, page]) : non-persistent overlay over the configured label (text: string/number/bool/nil) */
static int m_label(bvm *vm)
{
    static const char USE[] = "ld.label(key:int, text [, page:int])";
    check_count(vm, 2, 3, USE);
    int key = to_int(vm, 1, USE);
    const char *text = "";
    if (be_isstring(vm, 2) || be_isnumber(vm, 2) || be_isbool(vm, 2)) {
        text = be_tostring(vm, 2);
    } else if (!be_isnil(vm, 2)) {
        be_raise(vm, "type_error", USE);
    }
    int page = opt_int(vm, 3, -1, USE);
    return ret_bool(vm, H->label(page, key, text) == 0);
}

/* ld.bg(key, "#RRGGBB" [, page]) */
static int m_bg(bvm *vm)
{
    static const char USE[] = "ld.bg(key:int, \"#RRGGBB\" [, page:int])";
    check_count(vm, 2, 3, USE);
    int key = to_int(vm, 1, USE);
    uint8_t r, g, b;
    color_arg(vm, 2, USE, &r, &g, &b);
    int page = opt_int(vm, 3, -1, USE);
    return ret_bool(vm, H->bg(page, key, r, g, b) == 0);
}

/* ld.key_state(key, on [, text [, page]]) : on true / false / nil (= not known) */
static int m_key_state(bvm *vm)
{
    static const char USE[] = "ld.key_state(key:int, on:bool|nil [, text:string (<= 15 bytes) [, page:int]])";
    check_count(vm, 2, 4, USE);
    int key = to_int(vm, 1, USE);
    if (!be_isbool(vm, 2) && !be_isnil(vm, 2)) {
        be_raise(vm, "type_error", USE);
    }
    int state = be_isnil(vm, 2) ? -1 : be_tobool(vm, 2);
    const char *text = present(vm, 3) ? to_str(vm, 3, USE) : NULL;
    if (text && strlen(text) > SCRIPT_KEY_STATE_MAX) {
        be_raise(vm, "value_error", USE);
    }
    int page = opt_int(vm, 4, -1, USE);
    return ret_bool(vm, H->key_state(page, key, state, text) == 0);
}

/* real-valued argument: int or real (nan is rejected: value_error) */
static double to_real(bvm *vm, int idx, const char *use)
{
    if (!be_isnumber(vm, idx)) {
        be_raise(vm, "type_error", use);
    }
    double v = (double)be_toreal(vm, idx);
    if (v != v) {
        be_raise(vm, "value_error", use);
    }
    return v;
}

/* ld.knob_label(knob, text [, opts]) : side screen next to knob 1..6 (1 TL, 2 CL, 3 BL, 4 TR, 5 CR, 6 BR).
 * opts: {'fg': '#RRGGBB', 'bg': '#RRGGBB', 'icon': 'name.rgb565' ('' = none), 'page': int}. Overlay, RAM only. */
static int m_knob_label(bvm *vm)
{
    static const char USE[] = "ld.knob_label(knob:int, text [, opts:map{fg,bg,icon,page}])";
    check_count(vm, 2, 3, USE);
    int knob = to_int(vm, 1, USE);
    script_knob_label_t ov;
    memset(&ov, 0, sizeof(ov));
    ov.text = NULL;   /* nil: leave the label alone ("" clears it) */
    if (be_isstring(vm, 2) || be_isnumber(vm, 2) || be_isbool(vm, 2)) {
        ov.text = be_tostring(vm, 2);
    } else if (!be_isnil(vm, 2)) {
        be_raise(vm, "type_error", USE);
    }
    int page = -1;
    if (present(vm, 3)) {
        if (!be_isinstance(vm, 3) || !be_getmember(vm, 3, ".p") || !be_ismap(vm, -1)) {
            be_raise(vm, "type_error", USE);
        }
        be_pushiter(vm, -1);
        while (be_iter_hasnext(vm, -2)) {
            be_iter_next(vm, -2);   /* pushes key, value above the iterator */
            const char *key = be_isstring(vm, -2) ? be_tostring(vm, -2) : NULL;
            if (!key) {
                be_raise(vm, "type_error", USE);
            } else if (!strcmp(key, "fg") || !strcmp(key, "bg")) {
                bool is_fg = key[0] == 'f';
                uint8_t *rgb = is_fg ? ov.fg : ov.bg;
                if (!be_isstring(vm, -1) || !parse_color(be_tostring(vm, -1), &rgb[0], &rgb[1], &rgb[2])) {
                    be_raise(vm, "value_error", USE);
                }
                if (is_fg) {
                    ov.has_fg = true;
                } else {
                    ov.has_bg = true;
                }
            } else if (!strcmp(key, "icon")) {
                if (!be_isstring(vm, -1)) {
                    be_raise(vm, "type_error", USE);
                }
                ov.icon = be_tostring(vm, -1);
            } else if (!strcmp(key, "page")) {
                page = to_int(vm, -1, USE);
            } else {
                be_raise(vm, "value_error", USE);   /* unknown option: a typo must not pass silently */
            }
            be_pop(vm, 2);
        }
        be_pop(vm, 2); /* iterator + raw map: strings stay alive via the argument */
    }
    return ret_bool(vm, H->knob_label(page, knob, &ov) == 0);
}

/* ld.knob_value(knob, value, min, max [, page]) : number + bar on the side screen; value within [min, max]. */
static int m_knob_value(bvm *vm)
{
    static const char USE[] = "ld.knob_value(knob:int, value:number, min:number, max:number [, page:int])";
    check_count(vm, 4, 5, USE);
    int knob = to_int(vm, 1, USE);
    double v = to_real(vm, 2, USE);
    double lo = to_real(vm, 3, USE);
    double hi = to_real(vm, 4, USE);
    int page = opt_int(vm, 5, -1, USE);
    return ret_bool(vm, H->knob_value(page, knob, v, lo, hi) == 0);
}

/* ld.redraw([key]) */
static int m_redraw(bvm *vm)
{
    static const char USE[] = "ld.redraw([key:int])";
    check_count(vm, 0, 1, USE);
    return ret_bool(vm, H->redraw(opt_int(vm, 1, -1, USE)) == 0);
}

/* ld.button_color(id, "#RRGGBB") : id 0..7 */
static int m_button_color(bvm *vm)
{
    static const char USE[] = "ld.button_color(id:int, \"#RRGGBB\")";
    check_count(vm, 2, 2, USE);
    int id = to_int(vm, 1, USE);
    uint8_t r, g, b;
    color_arg(vm, 2, USE, &r, &g, &b);
    return ret_bool(vm, H->button_color(id, r, g, b) == 0);
}

static int m_vibrate(bvm *vm)
{
    static const char USE[] = "ld.vibrate(pattern:int)";
    check_count(vm, 1, 1, USE);
    return ret_bool(vm, H->vibrate(to_int(vm, 1, USE)) == 0);
}

/* ld.page(index_or_name) */
static int m_page(bvm *vm)
{
    static const char USE[] = "ld.page(index:int | name:string)";
    check_count(vm, 1, 1, USE);
    if (be_isstring(vm, 1)) {
        return ret_bool(vm, H->page_name(be_tostring(vm, 1)) == 0);
    }
    return ret_bool(vm, H->page_index(to_int(vm, 1, USE)) == 0);
}

static int m_brightness(bvm *vm)
{
    static const char USE[] = "ld.brightness(level:int 0..10)";
    check_count(vm, 1, 1, USE);
    return ret_bool(vm, H->brightness(to_int(vm, 1, USE)) == 0);
}

/* ld.log(value) : same text conversion as print() */
static int m_log(bvm *vm)
{
    check_count(vm, 1, 1, "ld.log(value)");
    const char *s = be_tostring(vm, 1);
    H->log(s ? s : "");
    be_return_nil(vm);
}

/* ld.tick(ms) : period of on_tick(); 0 disables */
static int m_tick(bvm *vm)
{
    static const char USE[] = "ld.tick(ms:int)";
    check_count(vm, 1, 1, USE);
    H->set_tick(to_int(vm, 1, USE));
    be_return_nil(vm);
}

static int m_millis(bvm *vm)
{
    check_count(vm, 0, 0, "ld.millis()");
    be_pushint(vm, (bint)H->now_ms());
    be_return(vm);
}

/* ld.include("name") : load SCRIPT_DIR/name.be into this VM (name without extension).
 * This is a native -> Berry re-entry (a new vm_exec on the C stack), so nesting is capped (SCRIPT_MAX_REENTRY). */
static int m_include(bvm *vm)
{
    static const char USE[] = "ld.include(name:string)";
    check_count(vm, 1, 1, USE);
    const char *name = to_str(vm, 1, USE);
    if (!script_vm_reenter()) {
        be_raise(vm, "include_error", "ld.include: nested too deeply (recursive include?)");
    }
    char *src = NULL;
    size_t len = 0;
    if (H->read_script(name, &src, &len) != 0) {
        script_vm_reenter_done();
        be_raise(vm, "io_error", "ld.include: script not found");
    }
    int r = be_loadbuffer(vm, name, src, len);
    free(src);
    if (r == 0) {
        r = be_pcall(vm, 0);
    }
    script_vm_reenter_done();
    if (r == BE_EXCEPTION && be_top(vm) >= 3 && be_isstring(vm, -2)) {
        /* hand the script's own error (type + message) to the includer instead of a generic one */
        be_raise(vm, be_tostring(vm, -2), be_tostring(vm, -1));
    } else if (r != 0) {
        be_raise(vm, "include_error", r == BE_MALLOC_FAIL ? "ld.include: out of memory" : "ld.include: failed");
    }
    be_return_nil(vm);
}

static int m_save(bvm *vm);
static int m_load(bvm *vm);

static const bntvmodobj_t ld_attrs[] = {
    be_native_module_function("label", m_label),
    be_native_module_function("bg", m_bg),
    be_native_module_function("key_state", m_key_state),
    be_native_module_function("knob_label", m_knob_label),
    be_native_module_function("knob_value", m_knob_value),
    be_native_module_function("redraw", m_redraw),
    be_native_module_function("button_color", m_button_color),
    be_native_module_function("vibrate", m_vibrate),
    be_native_module_function("page", m_page),
    be_native_module_function("brightness", m_brightness),
    be_native_module_function("log", m_log),
    be_native_module_function("tick", m_tick),
    be_native_module_function("millis", m_millis),
    be_native_module_function("include", m_include),
    be_native_module_function("save", m_save),
    be_native_module_function("load", m_load),
};

const bntvmodule_t be_native_module_ld = {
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

static const script_http_res_t *s_http_res;   /* input of http_build (script task only) */

/* {"status": int, "body": str [, "error": str]} for *s_http_res; runs under be_pcall in m_http */
static int http_build(bvm *vm)
{
    const script_http_res_t *res = s_http_res;
    be_stack_require(vm, 6 + BE_STACK_FREE_MIN);
    be_newobject(vm, "map");   /* pushes instance, then its raw map (.p) */
    map_set_int(vm, "status", (bint)res->status);
    map_set_str(vm, "body", res->body ? res->body : "");
    if (res->error[0]) {
        map_set_str(vm, "error", res->error);
    }
    be_pop(vm, 1);             /* drop raw map, keep instance */
    be_return(vm);
}

/*
 * net.http(method, url [, body [, headers_map [, timeout_ms]]])
 *   -> {"status": int, "body": str}  (status 0 and "error": str on transport failure)
 * Runs synchronously on the script task; the time spent does not count against the VM budget.
 */
static int m_http(bvm *vm)
{
    static const char USE[] = "net.http(method:string, url:string [, body:string [, headers:map [, timeout_ms:int]]])";
    check_count(vm, 2, 5, USE);
    script_http_req_t req;
    memset(&req, 0, sizeof(req));
    req.method = to_str(vm, 1, USE);
    req.url = to_str(vm, 2, USE);
    if (present(vm, 3)) {
        req.body = to_str(vm, 3, USE);
    }
    req.timeout_ms = opt_int(vm, 5, 5000, USE);
    if (req.timeout_ms < 100) {
        req.timeout_ms = 100;
    } else if (req.timeout_ms > 15000) {
        req.timeout_ms = 15000;
    }
    if (present(vm, 4)) {
        if (!be_isinstance(vm, 4) || !be_getmember(vm, 4, ".p") || !be_ismap(vm, -1)) {
            be_raise(vm, "type_error", USE);
        }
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
    }
    script_http_res_t res;
    memset(&res, 0, sizeof(res));
    int r = H->http(&req, &res);   /* the host extends the deadline by the time spent inside */
    if (r != 0 && res.status == 0 && !res.error[0]) {
        strcpy(res.error, "request failed");
    }
    /* Building the result allocates on the Berry heap and raises (non-locally) when that fails. res.body is a plain
     * malloc block that Berry's GC does not know, so the conversion runs in a protected call and the block is freed
     * whatever happens; the original error is raised again afterwards. */
    if (res.body && !script_vm_defer_free(res.body)) {
        free(res.body);   /* no slot to register it in: cannot be kept safely */
        res.body = NULL;
        be_raise(vm, "memory_error", "net.http: out of memory");
    }
    s_http_res = &res;
    be_pushntvfunction(vm, http_build);
    int pr = be_pcall(vm, 0);   /* a hard stop (deinit run by a collection) skips the rest: the VM frees the body */
    s_http_res = NULL;
    script_vm_defer_release(res.body);
    if (pr != 0) {
        if (pr == BE_EXCEPTION && be_top(vm) >= 2 && be_isstring(vm, -2) && be_isstring(vm, -1)) {
            be_raise(vm, be_tostring(vm, -2), be_tostring(vm, -1));
        }
        be_raise(vm, "memory_error", "net.http: out of memory");
    }
    be_return(vm);
}

/* net.mqtt(topic, payload [, qos [, retain]]) : queued on the shared MQTT client (mqtt.uri in config) */
static int m_mqtt(bvm *vm)
{
    static const char USE[] = "net.mqtt(topic:string, payload:string [, qos:int 0..2 [, retain:bool]])";
    check_count(vm, 2, 4, USE);
    const char *topic = to_str(vm, 1, USE);
    const char *payload = present(vm, 2) ? to_str(vm, 2, USE) : "";
    int qos = opt_int(vm, 3, 0, USE);
    bool retain = false;
    if (present(vm, 4)) {
        if (!be_isbool(vm, 4)) {
            be_raise(vm, "type_error", USE);
        }
        retain = be_tobool(vm, 4);
    }
    if (qos < 0 || qos > 2) {
        be_raise(vm, "value_error", "net.mqtt: qos 0..2");
    }
    return ret_bool(vm, H->mqtt(topic, payload, qos, retain) == 0);
}

/* net.wol(mac [, broadcast]) */
static int m_wol(bvm *vm)
{
    static const char USE[] = "net.wol(mac:string [, broadcast:string])";
    check_count(vm, 1, 2, USE);
    const char *mac = to_str(vm, 1, USE);
    const char *bc = present(vm, 2) ? to_str(vm, 2, USE) : NULL;
    return ret_bool(vm, H->wol(mac, bc) == 0);
}

static const bntvmodobj_t net_attrs[] = {
    be_native_module_function("http", m_http),
    be_native_module_function("mqtt", m_mqtt),
    be_native_module_function("wol", m_wol),
};

const bntvmodule_t be_native_module_net = {
    "net", net_attrs, sizeof(net_attrs) / sizeof(net_attrs[0]), NULL
};

/* ---------------------------------------------------------------- spotify
 * spotify.now_playing() -> {"title","artist","device","is_playing","shuffle","repeat" [,"volume"]} or nil (nothing active
 *                          or an error: see spotify.error())
 * spotify.cmd(op [, arg]) -> bool      op = play_pause|play|pause|next|prev|volume_up|volume_down|volume_set|shuffle|repeat|
 *                                            play_track|play_playlist|transfer_device
 *                                       arg: int for volume_up/down (step) and volume_set (target); string for play_track /
 *                                       play_playlist (URI or open.spotify.com URL) and transfer_device (device name or id)
 * spotify.error() -> text of the last failure ("" if the last call worked)
 * Both calls block the script task (HTTPS to api.spotify.com, ~0.3-1 s; bounded by the host); like net.http the time
 * does not count against the handler budget. */

static char s_spotify_err[SCRIPT_SPOTIFY_ERR_LEN];   /* script task only */
static const script_spotify_np_t *s_np;              /* input of np_build */

static void map_set_bool(bvm *vm, const char *k, bool v)
{
    be_pushstring(vm, k);
    be_pushbool(vm, v);
    be_data_insert(vm, -3);
    be_pop(vm, 2);
}

static int np_build(bvm *vm)
{
    const script_spotify_np_t *np = s_np;
    be_stack_require(vm, 6 + BE_STACK_FREE_MIN);
    be_newobject(vm, "map");
    map_set_str(vm, "title", np->title);
    map_set_str(vm, "artist", np->artist);
    map_set_str(vm, "device", np->device);
    map_set_str(vm, "repeat", np->repeat);
    map_set_bool(vm, "is_playing", np->playing);
    map_set_bool(vm, "shuffle", np->shuffle);
    if (np->volume >= 0) {
        map_set_int(vm, "volume", (bint)np->volume);
    }
    be_pop(vm, 1);
    be_return(vm);
}

static int m_sp_now_playing(bvm *vm)
{
    check_count(vm, 0, 0, "spotify.now_playing()");
    if (!H->spotify_now_playing) {
        be_raise(vm, "runtime_error", "spotify: not available");
    }
    script_spotify_np_t np;
    memset(&np, 0, sizeof(np));
    np.volume = -1;
    s_spotify_err[0] = 0;
    int r = H->spotify_now_playing(&np, s_spotify_err, sizeof(s_spotify_err));
    if (r != 0 || !np.active) {
        if (r != 0 && !s_spotify_err[0]) {
            strcpy(s_spotify_err, "request failed");
        }
        be_pushnil(vm);
        be_return(vm);
    }
    s_np = &np;
    be_pushntvfunction(vm, np_build);
    int pr = be_pcall(vm, 0);   /* map allocation can raise memory_error: np is on the C stack, nothing to free */
    s_np = NULL;
    if (pr != 0) {
        if (pr == BE_EXCEPTION && be_top(vm) >= 2 && be_isstring(vm, -2) && be_isstring(vm, -1)) {
            be_raise(vm, be_tostring(vm, -2), be_tostring(vm, -1));
        }
        be_raise(vm, "memory_error", "spotify.now_playing: out of memory");
    }
    be_return(vm);
}

static int m_sp_cmd(bvm *vm)
{
    static const char USE[] = "spotify.cmd(op:string [, arg:int|string])";
    check_count(vm, 1, 2, USE);
    const char *op = to_str(vm, 1, USE);
    bool has_arg = present(vm, 2);
    const char *str = (has_arg && be_isstring(vm, 2)) ? be_tostring(vm, 2) : NULL;
    bool has_value = has_arg && !str;
    if (has_value && !be_isint(vm, 2)) {   /* a real (0.0) would be read as raw integer storage by be_toint() */
        be_raise(vm, "type_error", USE);
    }
    int value = has_value ? to_int(vm, 2, USE) : 0;
    if (!H->spotify_cmd) {
        be_raise(vm, "runtime_error", "spotify: not available");
    }
    s_spotify_err[0] = 0;
    int r = H->spotify_cmd(op, str, value, has_value, s_spotify_err, sizeof(s_spotify_err));
    if (r != 0 && !s_spotify_err[0]) {
        strcpy(s_spotify_err, "request failed");
    }
    return ret_bool(vm, r == 0);
}

static int m_sp_error(bvm *vm)
{
    check_count(vm, 0, 0, "spotify.error()");
    be_pushstring(vm, s_spotify_err);
    be_return(vm);
}

static const bntvmodobj_t spotify_attrs[] = {
    be_native_module_function("now_playing", m_sp_now_playing),
    be_native_module_function("cmd", m_sp_cmd),
    be_native_module_function("error", m_sp_error),
};

const bntvmodule_t be_native_module_spotify = {
    "spotify", spotify_attrs, sizeof(spotify_attrs) / sizeof(spotify_attrs[0]), NULL
};

/* ---------------------------------------------------------------- json (guarded front for Berry's json module)
 *
 * Berry's json parser/dumper recurse in C once per nesting level. Parsing is the one place where the nesting comes
 * from outside (an HTTP response via net.http), so json.load first scans the text and refuses documents nested
 * deeper than SCRIPT_JSON_MAX_DEPTH. The stock module stays reachable under an alias name that is not a valid
 * identifier; "json" in the module table is this front, which forwards to it.
 */
#define JSON_STOCK_NAME ".json"

bntvmodule_t be_native_module_json_stock;            /* copy of the stock module under another name */

/* Deepest [ / { nesting of a JSON text, ignoring brackets inside strings. Returns > max as soon as it is exceeded. */
int script_json_depth(const char *s, int max)
{
    int depth = 0, deepest = 0;
    bool in_str = false;
    for (; *s; s++) {
        char c = *s;
        if (in_str) {
            if (c == '\\' && s[1]) {
                s++;
            } else if (c == '"') {
                in_str = false;
            }
        } else if (c == '"') {
            in_str = true;
        } else if (c == '[' || c == '{') {
            if (++depth > deepest) {
                deepest = depth;
                if (deepest > max) {
                    return deepest;
                }
            }
        } else if ((c == ']' || c == '}') && depth > 0) {
            depth--;
        }
    }
    return deepest;
}

/* json.<fn>(args...) -> stock json.<fn>(args...) */
static int json_forward(bvm *vm, const char *fn)
{
    int argc = be_top(vm);
    be_stack_require(vm, argc + 4 + BE_STACK_FREE_MIN);
    if (!be_getmodule(vm, JSON_STOCK_NAME)) {
        be_raise(vm, "internal_error", "json module unavailable");
    }
    be_getmember(vm, -1, fn);
    for (int i = 1; i <= argc; i++) {
        be_pushvalue(vm, i);
    }
    be_call(vm, argc);
    be_pop(vm, argc);
    be_return(vm);
}

static int m_json_load(bvm *vm)
{
    static const char USE[] = "json.load(text:string)";
    check_count(vm, 1, 1, USE);
    if (be_isstring(vm, 1) && script_json_depth(be_tostring(vm, 1), SCRIPT_JSON_MAX_DEPTH) > SCRIPT_JSON_MAX_DEPTH) {
        be_raise(vm, "value_error", "json.load: nesting too deep");
    }
    return json_forward(vm, "load");
}

/* Root class name of an instance ("list" / "map" also for subclasses), the way the stock json module decides. */
static bool root_class_is(bvm *vm, int idx, const char *name)
{
    if (!be_isinstance(vm, idx)) {
        return false;
    }
    be_pushvalue(vm, idx);
    for (;;) {
        be_getsuper(vm, -1);
        if (be_isnil(vm, -1)) {
            be_pop(vm, 1);
            break;
        }
        be_remove(vm, -2);
    }
    bool ret = !strcmp(be_classname(vm, -1), name);
    be_pop(vm, 1);
    return ret;
}

/* json.dump pre-check. The stock dumper recurses in C once per level without allocating, converts every value that is
 * not a list/map/number/bool/nil with be_tostring() (which runs a user-defined tostring() of an instance: user code
 * that could grow the structure after this check) and repeats a shared sub-list once per reference. So, before it runs:
 *   - nesting is bounded by `max` (a cyclic structure always exceeds it),
 *   - the total number of visited values is bounded (JSON_DUMP_MAX_NODES; the output is as large as the visit count),
 *   - instances other than list/map are refused (as values and as map keys): with none of them present no user code
 *     can run during the dump, so what is checked here is exactly what is dumped. */
#define JSON_DUMP_MAX_NODES 8192
enum { DUMP_OK = 0, DUMP_TOO_DEEP, DUMP_TOO_BIG, DUMP_UNSUPPORTED };

static int dump_check(bvm *vm, int idx, int depth, int max, int *budget)
{
    if (--*budget < 0) {
        return DUMP_TOO_BIG;
    }
    bool is_list = root_class_is(vm, idx, "list");
    if (!is_list && !root_class_is(vm, idx, "map")) {
        return be_isinstance(vm, idx) ? DUMP_UNSUPPORTED : DUMP_OK;   /* scalars add no nesting */
    }
    if (depth > max) {
        return DUMP_TOO_DEEP;
    }
    be_stack_require(vm, 5 + BE_STACK_FREE_MIN);
    int res = DUMP_OK;
    be_getmember(vm, idx, ".p");
    be_pushiter(vm, -1);
    while (res == DUMP_OK && be_iter_hasnext(vm, -2)) {
        be_iter_next(vm, -2);   /* list: value; map: key, value */
        if (!is_list && be_isinstance(vm, -2)) {
            res = DUMP_UNSUPPORTED;
        } else {
            res = dump_check(vm, be_absindex(vm, -1), depth + 1, max, budget);
        }
        be_pop(vm, is_list ? 1 : 2);
    }
    be_pop(vm, 2);   /* iterator + raw container */
    return res;
}

/* Raises unless the value can be dumped safely. */
static void dump_guard(bvm *vm, int idx)
{
    int budget = JSON_DUMP_MAX_NODES;
    switch (dump_check(vm, idx, 1, SCRIPT_JSON_MAX_DEPTH, &budget)) {
    case DUMP_TOO_DEEP:     be_raise(vm, "value_error", "json.dump / ld.save: nesting too deep"); break;
    case DUMP_TOO_BIG:      be_raise(vm, "value_error", "json.dump / ld.save: structure too large"); break;
    case DUMP_UNSUPPORTED:  be_raise(vm, "value_error", "json.dump / ld.save: only lists, maps and scalars can be dumped"); break;
    default: break;
    }
}

static int m_json_dump(bvm *vm)
{
    check_count(vm, 1, 2, "json.dump(value [, \"format\"])");
    /* json.dump() runs be_tostring() on its 2nd argument AFTER the check: an instance there could execute a user
     * tostring() that grows the checked structure. So only nil / bool / number / string are accepted (no user code). */
    if (be_top(vm) >= 2 && !(be_isnil(vm, 2) || be_isbool(vm, 2) || be_isnumber(vm, 2) || be_isstring(vm, 2))) {
        be_raise(vm, "value_error", "json.dump: the format argument must be a string or number");
    }
    dump_guard(vm, 1);
    return json_forward(vm, "dump");
}

/* ---------------------------------------------------------------- ld.save / ld.load (here because they use json) */

/* Replaces the value at the top of the stack by stock json.<fn>(value). */
static void json_apply(bvm *vm, const char *fn)
{
    be_stack_require(vm, 4 + BE_STACK_FREE_MIN);
    if (!be_getmodule(vm, JSON_STOCK_NAME)) {
        be_raise(vm, "internal_error", "json module unavailable");
    }
    be_getmember(vm, -1, fn);
    be_pushvalue(vm, -3);
    be_call(vm, 1);
    be_pop(vm, 1);          /* value, module, result */
    be_moveto(vm, -1, -3);
    be_pop(vm, 2);
}

static const char *data_name(bvm *vm, const char *use)
{
    const char *name = to_str(vm, 1, use);
    if (!script_data_name_ok(name) || strlen(name) != (size_t)be_strlen(vm, 1)) {     /* "a\0b" is not "a" */
        be_raise(vm, "value_error", "ld.save / ld.load: the name must be 1..32 characters of A-Z a-z 0-9 _ . -");
    }
    return name;
}

/* REQ-0032: ld.save(name, value) : nil deletes; on the card within about 2 s */
static int m_save(bvm *vm)
{
    static const char USE[] = "ld.save(name:string, value:nil|bool|int|real|string|list|map)";
    check_count(vm, 2, 2, USE);
    const char *name = data_name(vm, USE);
    const char *json = NULL;
    if (!be_isnil(vm, 2)) {
        if (!(be_isbool(vm, 2) || be_isnumber(vm, 2) || be_isstring(vm, 2) || be_isinstance(vm, 2))) {
            be_raise(vm, "type_error", USE);
        }
        dump_guard(vm, 2);
        be_pushvalue(vm, 2);
        json_apply(vm, "dump");
        json = be_tostring(vm, -1);
    }
    switch (H->save(name, json)) {
    case SCRIPT_DATA_FULL:       be_raise(vm, "value_error", "ld.save: more than 32 KB in total"); break;
    case SCRIPT_DATA_NO_MEM:     be_raise(vm, "memory_error", "ld.save: out of memory"); break;
    case SCRIPT_DATA_UNREADABLE: be_raise(vm, "io_error", "ld.save: the saved values could not be read when the device started"); break;
    case SCRIPT_DATA_DELETED:    be_raise(vm, "io_error", "ld.save: all stored data was deleted; reload the scripts"); break;
    default: break;
    }
    be_return_nil(vm);
}

static const char *s_load_json;     /* input of load_build (script task only) */

static int load_build(bvm *vm)      /* runs under be_pcall in m_load */
{
    be_stack_require(vm, 1 + BE_STACK_FREE_MIN);
    be_pushstring(vm, s_load_json);
    json_apply(vm, "load");
    be_return(vm);
}

/* REQ-0032: ld.load(name [, default]) */
static int m_load(bvm *vm)
{
    static const char USE[] = "ld.load(name:string [, default])";
    check_count(vm, 1, 2, USE);
    const bool has_default = be_top(vm) == 2;
    const char *name = data_name(vm, USE);
    char *json;
    if (H->load(name, &json) != SCRIPT_DATA_OK) {
        be_raise(vm, "memory_error", "ld.load: out of memory");     /* not the default: a script would save it over the value */
    }
    /* the file may have been edited on a PC */
    if (json && script_json_depth(json, SCRIPT_JSON_MAX_DEPTH) <= SCRIPT_JSON_MAX_DEPTH) {
        if (!script_vm_defer_free(json)) {      /* not known to the GC: see m_http */
            free(json);
            be_raise(vm, "memory_error", "ld.load: out of memory");
        }
        s_load_json = json;
        be_pushntvfunction(vm, load_build);
        int r = be_pcall(vm, 0);
        script_vm_defer_release(json);
        if (r != 0) {
            be_raise(vm, "memory_error", "ld.load: out of memory");
        }
        if (!be_isnil(vm, -1)) {
            be_return(vm);
        }
    } else {
        free(json);
    }
    if (has_default) {
        be_pushvalue(vm, 2);
        be_return(vm);
    }
    be_return_nil(vm);
}

static const bntvmodobj_t json_attrs[] = {
    be_native_module_function("load", m_json_load),
    be_native_module_function("dump", m_json_dump),
};

bntvmodule_t be_native_module_json_front = { "json", json_attrs, sizeof(json_attrs) / sizeof(json_attrs[0]), NULL };

be_extern_native_module(json);

void script_mods_init(void)
{
    be_native_module_json_stock = be_native_module(json);
    be_native_module_json_stock.name = JSON_STOCK_NAME;
}
