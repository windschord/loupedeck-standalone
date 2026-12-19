/*
 * Host-side smoke test: runs Berry snippets against stubbed ld/net modules.
 * Build+run: components/script/test/run_host_test.sh
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "script_vm.h"

static char g_log[4096];
static char g_calls[4096];
static int g_fail;

static void rec(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#include <stdarg.h>
static void rec(const char *fmt, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    strncat(g_calls, b, sizeof(g_calls) - strlen(g_calls) - 1);
    strncat(g_calls, ";", sizeof(g_calls) - strlen(g_calls) - 1);
}

static int h_label(int p, int k, const char *t) { rec("label(%d,%d,%s)", p, k, t); return 0; }
static int h_bg(int p, int k, uint8_t r, uint8_t g, uint8_t b) { rec("bg(%d,%d,%02x%02x%02x)", p, k, r, g, b); return 0; }
static int h_redraw(int k) { rec("redraw(%d)", k); return 0; }
static int h_btn(int id, uint8_t r, uint8_t g, uint8_t b) { rec("btn(%d,%02x%02x%02x)", id, r, g, b); return 0; }
static int h_vib(int p) { rec("vib(%d)", p); return 0; }
static int h_pidx(int i) { rec("page(%d)", i); return 0; }
static int h_pname(const char *n) { rec("page(%s)", n); return 0; }
static int h_bright(int l) { rec("bright(%d)", l); return 0; }
static void h_log(const char *l)
{
    strncat(g_log, l, sizeof(g_log) - strlen(g_log) - 1);
    strncat(g_log, "|", sizeof(g_log) - strlen(g_log) - 1);
}
static int h_http(const script_http_req_t *rq, script_http_res_t *rs)
{
    rec("http(%s,%s,%s,%d,%s=%s)", rq->method, rq->url, rq->body ? rq->body : "-", rq->n_headers,
        rq->n_headers ? rq->hdr[0][0] : "", rq->n_headers ? rq->hdr[0][1] : "");
    rs->status = 200;
    rs->body = strdup("{\"volume\": 42}");
    rs->len = strlen(rs->body);
    return 0;
}
static int h_mqtt(const char *t, const char *p, int q, bool r) { rec("mqtt(%s,%s,%d,%d)", t, p, q, r); return 0; }
static int h_wol(const char *m, const char *b) { rec("wol(%s,%s)", m, b ? b : "-"); return 0; }
static int h_read(const char *n, char **buf, size_t *len)
{
    if (strcmp(n, "lib")) {
        return -1;
    }
    *buf = strdup("import global\nglobal.lib_loaded = 7\n");
    *len = strlen(*buf);
    return 0;
}
static int h_knob_label(int p, int k, const script_knob_label_t *o)
{
    rec("knob_label(%d,%d,%s,fg=%s%02x%02x%02x,bg=%s%02x%02x%02x,icon=%s)", p, k, o->text ? o->text : "<null>",
        o->has_fg ? "" : "-", o->fg[0], o->fg[1], o->fg[2], o->has_bg ? "" : "-", o->bg[0], o->bg[1], o->bg[2],
        o->icon ? o->icon : "<null>");
    return k >= 1 && k <= 6 ? 0 : -1;
}
static int h_knob_value(int p, int k, double v, double lo, double hi)
{
    rec("knob_value(%d,%d,%g,%g,%g)", p, k, v, lo, hi);
    return k >= 1 && k <= 6 && hi > lo ? 0 : -1;
}
static void h_tick(int ms) { rec("tick(%d)", ms); }
static uint32_t h_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static int g_sp_active = 1;
static int h_sp_np(script_spotify_np_t *np, char *err, size_t n)
{
    rec("sp_np");
    if (g_sp_active < 0) {
        snprintf(err, n, "boom");
        return -1;
    }
    np->active = g_sp_active != 0;
    np->playing = true;
    np->volume = 33;
    strcpy(np->repeat, "off");
    strcpy(np->title, "Song \xe6\x97\xa5");
    strcpy(np->artist, "A, B");
    strcpy(np->device, "Kitchen");
    return 0;
}
static int h_sp_cmd(const char *op, const char *str, int v, bool has, char *err, size_t n)
{
    rec("sp_cmd(%s,%s,%d,%d)", op, str ? str : "-", v, has);
    if (!strcmp(op, "bad")) {
        snprintf(err, n, "unknown spotify op");
        return -1;
    }
    if (!strcmp(op, "silent")) {
        return -1;   /* host returned a failure without a message */
    }
    return 0;
}

static const script_host_t HOST = {
    h_label, h_bg, h_redraw, h_btn, h_vib, h_pidx, h_pname, h_bright, h_log, h_http, h_mqtt, h_wol, h_read, h_tick, h_now,
    h_sp_np, h_sp_cmd, h_knob_label, h_knob_value,
};

static void expect(const char *what, int cond)
{
    if (!cond) {
        printf("FAIL: %s\n  calls: %s\n  log: %s\n", what, g_calls, g_log);
        g_fail++;
    } else {
        printf("ok:   %s\n", what);
    }
}

static void reset(void)
{
    g_calls[0] = 0;
    g_log[0] = 0;
}

int main(void)
{
    char err[200];
    script_vm_set_host(&HOST);
    script_vm_set_budget(300);
    expect("open vm", script_vm_open());

    /* 1. module calls + print + import */
    const char *s1 =
        "import ld\nimport net\nimport json\n"
        "def on_knob(id, delta)\n"
        "  var r = net.http('POST', 'http://h/vol', '{\"d\":1}', {'X-Key': 'abc'})\n"
        "  var v = json.load(r['body'])['volume']\n"
        "  ld.label(3, 'Vol ' + str(v))\n"
        "  ld.bg(3, '#102030')\n"
        "  ld.redraw(3)\n"
        "  print('vol', v)\n"
        "end\n"
        "def on_button(id, pressed)\n"
        "  net.mqtt('home/light', pressed ? 'ON' : 'OFF', 1, true)\n"
        "  ld.button_color(id, '#ff0000'); ld.vibrate(1); ld.page('Home'); ld.page(2); ld.brightness(5)\n"
        "  net.wol('aa:bb:cc:dd:ee:ff')\n"
        "end\n"
        "def fn_with_args(a, b, c, d) ld.log(str(a) + '/' + str(b) + '/' + str(c) + '/' + str(d)) end\n"
        "import global\nld.tick(500)\nld.include('lib')\nprint('lib', global.lib_loaded)\n";
    expect("load script", script_vm_run("main.be", s1, strlen(s1), err, sizeof(err)) == 0);
    expect("tick + include + print", strstr(g_calls, "tick(500)") && strstr(g_log, "lib 7"));
    expect("has on_knob", script_vm_has("on_knob") && !script_vm_has("on_tick"));

    reset();
    script_arg_t a[2] = { { SA_INT, { .i = 2 } }, { SA_INT, { .i = 1 } } };
    expect("on_knob call", script_vm_call("on_knob", a, 2, err, sizeof(err)) == 0);
    expect("http + json + label/bg/redraw", strstr(g_calls, "http(POST,http://h/vol,{\"d\":1},1,X-Key=abc)")
           && strstr(g_calls, "label(-1,3,Vol 42)") && strstr(g_calls, "bg(-1,3,102030)") && strstr(g_calls, "redraw(3)")
           && strstr(g_log, "vol 42"));

    reset();
    script_arg_t b[2] = { { SA_INT, { .i = 4 } }, { SA_BOOL, { .b = 1 } } };
    expect("on_button call", script_vm_call("on_button", b, 2, err, sizeof(err)) == 0);
    expect("mqtt/button/page/brightness/wol", strstr(g_calls, "mqtt(home/light,ON,1,1)") && strstr(g_calls, "btn(4,ff0000)")
           && strstr(g_calls, "vib(1)") && strstr(g_calls, "page(Home)") && strstr(g_calls, "page(2)")
           && strstr(g_calls, "bright(5)") && strstr(g_calls, "wol(aa:bb:cc:dd:ee:ff,-)"));

    /* spotify module: now-playing on a key + commands */
    const char *sp =
        "def show()\n"
        "  var np = spotify.now_playing()\n"
        "  if np == nil ld.label(5, 'idle') return false end\n"
        "  ld.label(5, np['title'] + ' / ' + np['artist'] + ' ' + str(np['volume']) + (np['is_playing'] ? ' >' : ' ||') + np['device'] + np['repeat'] + str(np['shuffle']))\n"
        "  return true\n"
        "end\n"
        "def cmds()\n"
        "  var r = [spotify.cmd('play_pause'), spotify.cmd('volume_up', 10), spotify.cmd('volume_set', 0), spotify.cmd('play_track', 'spotify:track:abc'), spotify.cmd('bad')]\n"
        "  ld.log(str(r) + spotify.error())\n"
        "  spotify.cmd('silent')\n"
        "  ld.log('[' + spotify.error() + ']')\n"
        "  spotify.cmd('next')\n"
        "  ld.log('<' + spotify.error() + '>')\n"
        "end\n";
    expect("load spotify script", script_vm_run("sp.be", sp, strlen(sp), err, sizeof(err)) == 0);
    reset();
    expect("spotify.now_playing builds the map", script_vm_call("show", NULL, 0, err, sizeof(err)) == 0 &&
           strstr(g_calls, "label(-1,5,Song \xe6\x97\xa5 / A, B 33 >Kitchenoff"));
    reset();
    g_sp_active = 0;
    expect("nothing active -> nil", script_vm_call("show", NULL, 0, err, sizeof(err)) == 0 && strstr(g_calls, "label(-1,5,idle)"));
    reset();
    g_sp_active = -1;
    expect("failure -> nil + error()", script_vm_call("show", NULL, 0, err, sizeof(err)) == 0 && strstr(g_calls, "label(-1,5,idle)"));
    g_sp_active = 1;
    reset();
    expect("spotify.cmd", script_vm_call("cmds", NULL, 0, err, sizeof(err)) == 0 &&
           strstr(g_calls, "sp_cmd(play_pause,-,0,0);sp_cmd(volume_up,-,10,1);sp_cmd(volume_set,-,0,1);sp_cmd(play_track,spotify:track:abc,0,0);sp_cmd(bad,-,0,0);") &&
           strstr(g_log, "[true, true, true, true, false]unknown spotify op") && strstr(g_log, "[request failed]") && strstr(g_log, "<>"));

    reset();
    script_arg_t c[4] = { { SA_INT, { .i = 1 } }, { SA_STR, { .s = "x" } }, { SA_REAL, { .r = 1.5 } }, { SA_NIL, { 0 } } };
    expect("mixed args", script_vm_call("fn_with_args", c, 4, err, sizeof(err)) == 0 && strstr(g_log, "1/x/1.5/nil"));
    expect("missing fn -> 1", script_vm_call("nope", NULL, 0, err, sizeof(err)) == 1);

    /* 2. errors */
    reset();
    const char *bad = "def f(\n";
    expect("syntax error reported", script_vm_run("bad.be", bad, strlen(bad), err, sizeof(err)) != 0 && err[0]);
    printf("      (%s)\n", err);
    const char *thr = "def boom() raise 'my_error', 'oops' end\n";
    script_vm_run("t.be", thr, strlen(thr), err, sizeof(err));
    expect("runtime error", script_vm_call("boom", NULL, 0, err, sizeof(err)) == -1 && strstr(err, "oops"));
    reset();
    const char *badarg = "def ba() ld.bg(1, 'red') end\n";
    script_vm_run("t.be", badarg, strlen(badarg), err, sizeof(err));
    expect("bad color raises", script_vm_call("ba", NULL, 0, err, sizeof(err)) == -1 && strstr(err, "value_error") && strstr(err, "ld.bg"));

    /* side screens: ld.knob_label / ld.knob_value */
    reset();
    const char *kn =
        "def knobs()\n"
        "  ld.knob_label(1, 'Vol')\n"
        "  ld.knob_label(2, 'Bass', {'fg': '#ff8000', 'bg': '#102030', 'icon': 'a.rgb565', 'page': 3})\n"
        "  ld.knob_label(3, nil, {'icon': ''})\n"
        "  ld.knob_label(4, '', {'bg': '#102030'})\n"
        "  ld.knob_label(5, nil, {'bg': '#102030'})\n"
        "  ld.knob_label(6, 42)\n"
        "  ld.knob_value(5, 30, 0, 100)\n"
        "  ld.knob_value(4, 0.25, 0.0, 1, 2)\n"
        "  ld.knob_value(1, -3, -10, 10)\n"
        "  ld.log(str(ld.knob_label(9, 'x')) + '/' + str(ld.knob_value(1, 5, 1, 1)))\n"
        "end\n";
    script_vm_run("kn.be", kn, strlen(kn), err, sizeof(err));
    expect("knobs() runs", script_vm_call("knobs", NULL, 0, err, sizeof(err)) == 0);
    expect("knob_label: text only (page/colors unset)", strstr(g_calls, "knob_label(-1,1,Vol,fg=-000000,bg=-000000,icon=<null>)") != NULL);
    expect("knob_label: fg/bg/icon/page opts", strstr(g_calls, "knob_label(3,2,Bass,fg=ff8000,bg=102030,icon=a.rgb565)") != NULL);
    expect("knob_label: nil text -> unchanged (NULL), icon '' clears", strstr(g_calls, "knob_label(-1,3,<null>,fg=-000000,bg=-000000,icon=)") != NULL);
    expect("knob_label: '' text clears the label", strstr(g_calls, "knob_label(-1,4,,fg=-000000,bg=102030,icon=<null>)") != NULL);
    expect("knob_label: nil text + bg only", strstr(g_calls, "knob_label(-1,5,<null>,fg=-000000,bg=102030,icon=<null>)") != NULL);
    expect("knob_label: number text", strstr(g_calls, "knob_label(-1,6,42,") != NULL);
    expect("knob_value: int + real + page", strstr(g_calls, "knob_value(-1,5,30,0,100)") && strstr(g_calls, "knob_value(2,4,0.25,0,1)")
           && strstr(g_calls, "knob_value(-1,1,-3,-10,10)"));
    expect("host refusal -> false", strstr(g_log, "false/false") != NULL);

    /* 3. runaway guard */
    const char *loop = "def spin() while true end end\n"
                       "def spin2() while true try while true end except .. end end end\n";   /* swallows timeout_error: see host_hardening.c */
    script_vm_run("l.be", loop, strlen(loop), err, sizeof(err));
    uint32_t t0 = h_now();
    int r = script_vm_call("spin", NULL, 0, err, sizeof(err));
    uint32_t dt = h_now() - t0;
    expect("infinite loop aborted by budget", r == -1 && strstr(err, "timeout_error") && dt < 2000);
    printf("      (aborted after %u ms)\n", dt);
    expect("vm still usable after timeout", script_vm_call("fn_with_args", c, 4, err, sizeof(err)) == 0);

    /* 4. file access is not available */
    reset();
    const char *io = "var f = open('/data/config.json')\n";
    expect("no file io", script_vm_run("io.be", io, strlen(io), err, sizeof(err)) != 0);
    const char *os = "import os\n";
    expect("no os module", script_vm_run("os.be", os, strlen(os), err, sizeof(err)) != 0);

    /* 5. README examples (kept in sync by hand) */
    script_vm_open();
    reset();
    static const char EX1[] =
"# main.be  (ノブ CR = id 5 で音量, キー 3 に現在値を表示)\n"
"import json\n"
"var HA = 'http://homeassistant.local:8123'\n"
"var HDR = {'Authorization': 'Bearer <long-lived token>', 'Content-Type': 'application/json'}\n"
"var vol = 30\n"
"\n"
"def set_volume(v)\n"
"  var r = net.http('POST', HA + '/api/services/media_player/volume_set',\n"
"                   json.dump({'entity_id': 'media_player.living', 'volume_level': v / 100.0}), HDR)\n"
"  if r['status'] == 200\n"
"    ld.label(3, 'Vol ' + str(v))\n"
"  else\n"
"    ld.label(3, 'ERR ' + str(r['status']))\n"
"  end\n"
"end\n"
"\n"
"def on_knob(id, delta)\n"
"  if id != 5 return end\n"
"  vol += delta * 2\n"
"  if vol < 0 vol = 0 end\n"
"  if vol > 100 vol = 100 end\n"
"  set_volume(vol)\n"
"end\n"
"\n"
"ld.label(3, 'Vol ' + str(vol))\n";
    static const char EX2[] =
"var on = false\n"
"def paint()\n"
"  ld.label(0, on ? 'Light ON' : 'Light OFF')\n"
"  ld.bg(0, on ? '#B08000' : '#202020')\n"
"  ld.button_color(0, on ? '#FFC000' : '#000000')\n"
"end\n"
"\n"
"def on_button(id, pressed)\n"
"  if id != 0 || !pressed return end\n"
"  on = !on\n"
"  net.mqtt('home/light/set', on ? 'ON' : 'OFF', 0, true)\n"
"  ld.vibrate(1)\n"
"  paint()\n"
"end\n"
"\n"
"paint()\n";
    expect("README example 1 loads", script_vm_run("ex1.be", EX1, strlen(EX1), err, sizeof(err)) == 0);
    script_arg_t k5[2] = { { SA_INT, { .i = 5 } }, { SA_INT, { .i = 1 } } };
    expect("example 1: knob -> http + label", script_vm_call("on_knob", k5, 2, err, sizeof(err)) == 0
           && strstr(g_calls, "http(POST,http://homeassistant.local:8123/api/services/media_player/volume_set")
           && strstr(g_calls, "label(-1,3,Vol 32)"));
    script_vm_open();
    reset();
    expect("README example 2 loads", script_vm_run("ex2.be", EX2, strlen(EX2), err, sizeof(err)) == 0);
    script_arg_t b0[2] = { { SA_INT, { .i = 0 } }, { SA_BOOL, { .b = 1 } } };
    reset();
    expect("example 2: button -> mqtt + label", script_vm_call("on_button", b0, 2, err, sizeof(err)) == 0
           && strstr(g_calls, "mqtt(home/light/set,ON,0,1)") && strstr(g_calls, "label(-1,0,Light ON)"));

    /* README example 3 (side screen volume bar) */
    static const char EX3[] =
"var vol = 30\n"
"ld.knob_label(5, 'Vol', {'fg': '#FFFFFF', 'bg': '#102030'})\n"
"ld.knob_value(5, vol, 0, 100)\n"
"\n"
"def on_knob(id, delta)\n"
"  if id != 5 return end\n"
"  vol += delta * 2\n"
"  if vol < 0 vol = 0 end\n"
"  if vol > 100 vol = 100 end\n"
"  ld.knob_value(5, vol, 0, 100)\n"
"end\n";
    script_vm_open();
    reset();
    expect("README example 3 loads", script_vm_run("ex3.be", EX3, strlen(EX3), err, sizeof(err)) == 0
           && strstr(g_calls, "knob_label(-1,5,Vol,fg=ffffff,bg=102030,icon=<null>)") && strstr(g_calls, "knob_value(-1,5,30,0,100)"));
    reset();
    expect("example 3: knob -> knob_value", script_vm_call("on_knob", k5, 2, err, sizeof(err)) == 0
           && strstr(g_calls, "knob_value(-1,5,32,0,100)"));

    script_vm_close();
    printf(g_fail ? "FAILED (%d)\n" : "ALL PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
