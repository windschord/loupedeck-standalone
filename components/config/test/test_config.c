/*
 * Host tests for the pure part of the configuration (config_validate.c) and the script-name rule
 * (script_store.c, compiled in unchanged). Table driven; run with -Wall -Wextra -Werror (+ASan/UBSan in CI).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "../config_internal.h"
#include "../default_config.h"
#include "../../render/include/builtin_icons.h"
#include "../../script/script_store.c" /* script_name_valid() (the rest of the file only needs libc + cJSON) */

static int g_fail, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ------------------------------------------------------------------ config_parse_color */
static void test_color(void)
{
    static const struct { const char *s; bool ok; uint8_t r, g, b; } t[] = {
        { "#000000", true, 0, 0, 0 },       { "#FFFFFF", true, 255, 255, 255 }, { "#ffffff", true, 255, 255, 255 },
        { "#0050A0", true, 0x00, 0x50, 0xa0 }, { "#aBcDeF", true, 0xab, 0xcd, 0xef }, { "#FF0000", true, 255, 0, 0 },
        { "#12345", false, 0, 0, 0 },       { "#1234567", false, 0, 0, 0 },     { "123456", false, 0, 0, 0 },
        { "#12345g", false, 0, 0, 0 },      { "", false, 0, 0, 0 },             { "#", false, 0, 0, 0 },
        { " #123456", false, 0, 0, 0 },     { "#+12345", false, 0, 0, 0 },      { "#-12345", false, 0, 0, 0 },
        { "#0x1234", false, 0, 0, 0 },      { "#12 456", false, 0, 0, 0 },      { "#12345\n", false, 0, 0, 0 },
        { "red", false, 0, 0, 0 },          { NULL, false, 0, 0, 0 },
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        uint8_t r = 9, g = 9, b = 9;
        bool ok = config_parse_color(t[i].s, &r, &g, &b);
        CHECK(ok == t[i].ok, "color '%s': got %d", t[i].s ? t[i].s : "(null)", ok);
        if (ok && t[i].ok) {
            CHECK(r == t[i].r && g == t[i].g && b == t[i].b, "color '%s' value %02x%02x%02x", t[i].s, r, g, b);
        }
        if (!ok) {
            CHECK(r == 9 && g == 9 && b == 9, "color '%s': outputs touched on failure", t[i].s ? t[i].s : "(null)");
        }
    }
    CHECK(config_rgb565(0xff, 0xff, 0xff) == 0xffff && config_rgb565(0, 0, 0) == 0 && config_rgb565(0xf8, 0, 0) == 0xf800 &&
          config_rgb565(0, 0xfc, 0) == 0x07e0 && config_rgb565(0, 0, 0xf8) == 0x001f, "rgb565 packing");
}

/* ------------------------------------------------------------------ REQ-0040, REQ-0042: built-in icons, on/off keys */
static bool page_ok(const char *kind, const char *entry)
{
    char text[400], err[128];
    snprintf(text, sizeof(text), "{\"pages\":[{\"name\":\"P\",\"%s\":[{\"index\":1,%s}]}]}", kind, entry);
    cJSON *j = cJSON_Parse(text);
    const bool ok = j && config_validate(j, err, sizeof(err)) == ESP_OK;
    cJSON_Delete(j);
    return ok;
}

static void test_builtin_icon_refs(void)
{
    CHECK(!strcmp(config_icon_builtin("builtin:skip-back"), "skip-back") && config_icon_ref_valid("builtin:skip-back"), "built-in icon");
    CHECK(config_icon_builtin("builtin:12345678901234567890123456789012") && !config_icon_builtin("builtin:123456789012345678901234567890123"),
          "32 characters at most");
    static const char *const bad[] = { "builtin:", "builtin:A", "builtin:a.b", "builtin:a b", "builtin:../x", "Builtin:a", "a.rgb565", "", NULL };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(!config_icon_builtin(bad[i]), "no built-in icon: '%s'", bad[i] ? bad[i] : "(null)");
    }
    CHECK(config_icon_ref_valid("a.rgb565") && !config_icon_ref_valid("builtin:") && !config_icon_ref_valid("x") && !config_icon_ref_valid(NULL),
          "file or built-in icon");
    CHECK(!config_icon_name_valid("builtin:copy"), "never a file name");

    static const char *const both[] = { "keys", "knobs" };
    for (int i = 0; i < 2; i++) {
        CHECK(page_ok(both[i], "\"icon\":\"builtin:copy\",\"icon_color\":\"#60A5FA\""), "%s: built-in icon", both[i]);
        CHECK(page_ok(both[i], "\"icon\":\"builtin:from-a-newer-firmware\""), "%s: an unknown name is kept", both[i]);
        CHECK(!page_ok(both[i], "\"icon\":\"builtin:No\""), "%s: bad name", both[i]);
        CHECK(!page_ok(both[i], "\"icon_color\":\"red\"") && !page_ok(both[i], "\"icon_color\":5"), "%s: bad icon_color", both[i]);
    }
    CHECK(page_ok("keys", "\"toggle\":true") && page_ok("keys", "\"toggle\":false") && !page_ok("keys", "\"toggle\":1"), "toggle is a bool");

    config_knob_label_ov_t ov = { .icon = "builtin:copy" };
    CHECK(config_knob_label_valid(&ov), "side screen overlay");
    cJSON *k = cJSON_Parse("{\"label\":\"Volume\",\"icon\":\"builtin:volume-2\",\"label_color\":\"#112233\"}");
    config_knob_disp_t d;
    config_knob_disp_init(&d);
    CHECK(d.icon_r == 255 && d.icon_g == 255 && d.icon_b == 255, "white by default");
    config_knob_from_json(k, &d);
    CHECK(d.icon_r == 0x11 && d.icon_g == 0x22 && d.icon_b == 0x33, "the icon takes the label colour");
    cJSON_AddStringToObject(k, "icon_color", "#4ADE80");
    config_knob_from_json(k, &d);
    CHECK(d.icon_r == 0x4a && d.icon_g == 0xde && d.icon_b == 0x80 && d.label_r == 0x11, "icon_color");
    /* REQ-0041: the amount is shown while it is known, and only then */
    CHECK(!d.has_value, "no amount yet");
    knob_overlay_t o;
    memset(&o, 0, sizeof(o));
    config_knob_overlay_show(&o, "\xEF\x80\xA8", true, 68, 0, 100);
    config_knob_apply_overlay(&o, &d);
    CHECK(d.has_value && d.value == 68 && d.vmin == 0 && d.vmax == 100, "amount for the number and the bar");
    CHECK(!strcmp(d.base_label, "Volume") && strcmp(d.label, "Volume"), "the configured label is still known under a dial");
    config_knob_overlay_show(&o, "\xEF\x80\xA8\n--", false, 0, 0, 0);
    config_knob_disp_init(&d);
    config_knob_from_json(k, &d);
    config_knob_apply_overlay(&o, &d);
    CHECK(!d.has_value, "the amount is not known any more");
    cJSON_Delete(k);
}

/* REQ-0065: a knob that shows a value which arrives by MQTT */
static void test_knob_value(void)
{
    char s[400];
    static const char *const good[] = {
        "{'type':'mqtt','topic':'home/light/level'}",
        "{'type':'mqtt','topic':'zigbee2mqtt/lamp','field':'brightness','min':0,'max':254,'percent':true}",
        "{'type':'mqtt','topic':'t','min':-20.5}",
        "{'type':'mqtt','topic':'t','later':1}",
    };
    static const char *const bad[] = {
        "1", "[]", "{}", "{'type':'http','topic':'t'}", "{'topic':'t'}", "{'type':'mqtt'}", "{'type':'mqtt','topic':''}", "{'type':'mqtt','topic':5}",
        "{'type':'mqtt','topic':'home/+/level'}", "{'type':'mqtt','topic':'home/#'}", "{'type':'mqtt','topic':'a\\nb'}",
        "{'type':'mqtt','topic':'t','field':''}", "{'type':'mqtt','topic':'t','field':1}", "{'type':'mqtt','topic':'t','field':'a\\u0001'}",
        "{'type':'mqtt','topic':'t','min':'0'}", "{'type':'mqtt','topic':'t','max':true}", "{'type':'mqtt','topic':'t','min':100}",
        "{'type':'mqtt','topic':'t','min':5,'max':5}", "{'type':'mqtt','topic':'t','max':-1}", "{'type':'mqtt','topic':'t','percent':1}",
    };
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]) + sizeof(bad) / sizeof(bad[0]); i++) {
        const bool ok = i < sizeof(good) / sizeof(good[0]);
        snprintf(s, sizeof(s), "'value':%s", ok ? good[i] : bad[i - sizeof(good) / sizeof(good[0])]);
        for (char *p = s; *p; p++) {
            *p = *p == '\'' ? '"' : *p;
        }
        CHECK(page_ok("knobs", s) == ok, "%s", s);
        char k[440];
        snprintf(k, sizeof(k), "{%s}", s);
        cJSON *j = cJSON_Parse(k);
        config_knob_source_t src;
        CHECK(j && config_knob_source_from_json(j, &src) == ok, "read: %s", s);
        cJSON_Delete(j);
    }
    for (int n = 47; n <= 128; n += n == 47 ? 1 : n == 48 ? 79 : 1) {   /* 47, 48, 127, 128 */
        char name[129] = { 0 };
        memset(name, 'a', (size_t)n);
        snprintf(s, sizeof(s), "\"value\":{\"type\":\"mqtt\",\"topic\":\"%s\"}", name);
        CHECK(page_ok("knobs", s) == (n <= 127), "topic of %d bytes", n);
        snprintf(s, sizeof(s), "\"value\":{\"type\":\"mqtt\",\"topic\":\"t\",\"field\":\"%s\"}", name);
        CHECK(page_ok("knobs", s) == (n <= 47), "field of %d bytes", n);
    }
    char err[160];
    cJSON *j = cJSON_Parse("{\"pages\":[{\"name\":\"P\",\"knobs\":[{\"index\":0,\"value\":{\"type\":\"mqtt\",\"topic\":\"t\"}}]}]}");
    CHECK(config_validate(j, err, sizeof(err)) != ESP_OK && strstr(err, "knob index 1..6"), "no side screen: %s", err);
    cJSON_Delete(j);
    config_set_action_validator(NULL);
    CHECK(!page_ok("knobs", "\"dial\":{\"type\":\"service_dial\"},\"value\":{\"type\":\"mqtt\",\"topic\":\"t\"}"), "a dial has its own value");

    config_knob_source_t src;
    CHECK(!config_knob_source_from_json(NULL, &src), "no entry");
    j = cJSON_Parse("{\"index\":1,\"label\":\"Temp\",\"value\":{\"type\":\"mqtt\",\"topic\":\"room/temp\"}}");
    CHECK(config_knob_source_from_json(j, &src) && !strcmp(src.topic, "room/temp") && !src.field[0] && src.vmin == 0 && src.vmax == 100 && !src.percent, "defaults");
    config_knob_disp_t d;
    config_knob_disp_init(&d);
    config_knob_from_json(j, &d);
    CHECK(d.present && !d.has_value, "no number before a value arrived");
    config_knob_source_show(&src, 21.5, &d);
    CHECK(d.present && d.has_value && d.value == 21.5 && d.vmin == 0 && d.vmax == 100, "as it arrived");
    cJSON_Delete(j);
    j = cJSON_Parse("{\"index\":1,\"value\":{\"type\":\"mqtt\",\"topic\":\"t\",\"field\":\"brightness\",\"min\":4,\"max\":254,\"percent\":true}}");
    CHECK(config_knob_source_from_json(j, &src) && !strcmp(src.field, "brightness") && src.vmin == 4 && src.vmax == 254 && src.percent, "all fields");
    static const struct { double in, out; } P[] = { { 4, 0 }, { 254, 100 }, { 129, 50 }, { 5, 0 }, { 6, 1 }, { 253, 100 }, { 0, 0 }, { -1e300, 0 }, { 1e300, 100 } };
    for (size_t i = 0; i < sizeof(P) / sizeof(P[0]); i++) {
        config_knob_disp_init(&d);
        config_knob_source_show(&src, P[i].in, &d);
        CHECK(d.present && d.has_value && d.value == P[i].out && d.vmin == 0 && d.vmax == 100, "%g -> %g", P[i].in, d.value);
    }
    cJSON_Delete(j);
}

static void test_key_state(void)
{
    config_key_t k;
    memset(&k, 0x5a, sizeof(k));
    config_key_text(&k, "192.", CONFIG_LABEL_LARGE, 0x1234);
    CHECK(k.present && !strcmp(k.label, "192.") && k.label_size == CONFIG_LABEL_LARGE && k.label_pos == CONFIG_LABEL_CENTER && k.bg565 == 0x1234 && !k.icon[0] &&
          k.state == CONFIG_STATE_NONE && !k.dimmed && !k.notice, "a key of the device itself");
    CHECK((k.label_r & k.label_g & k.label_b & k.icon_r & k.icon_g & k.icon_b) == 0xff, "its text and its icon are white");
    config_key_from_json(NULL, &k);
    CHECK(!k.present && k.state == CONFIG_STATE_NONE, "no entry");
    cJSON *j = cJSON_Parse("{\"index\":1,\"bg\":\"#102030\",\"label\":\"Light\",\"icon\":\"builtin:lightbulb\",\"label_size\":\"large\",\"label_pos\":\"top\"}");
    config_key_from_json(j, &k);
    CHECK(k.present && !strcmp(k.label, "Light") && !strcmp(k.icon, "builtin:lightbulb") && k.bg565 == config_rgb565(0x10, 0x20, 0x30) &&
          k.label_r == 255 && k.icon_b == 255 && k.label_size == CONFIG_LABEL_LARGE && k.label_pos == CONFIG_LABEL_TOP, "fields");
    CHECK(k.state == CONFIG_STATE_NONE, "an ordinary key has no state");
    cJSON_AddFalseToObject(j, "toggle");
    config_key_from_json(j, &k);
    CHECK(k.state == CONFIG_STATE_NONE, "toggle false");
    cJSON_DeleteItemFromObject(j, "toggle");
    cJSON_AddTrueToObject(j, "toggle");
    config_key_from_json(j, &k);
    CHECK(k.state == CONFIG_STATE_UNKNOWN && !k.state_text[0], "an on/off key starts with an unknown state, not with off");

    key_overlay_t o;
    memset(&o, 0, sizeof(o));
    config_key_apply_overlay(NULL, &k);
    config_key_apply_overlay(&o, &k);
    CHECK(k.state == CONFIG_STATE_UNKNOWN && !strcmp(k.label, "Light"), "empty overlay changes nothing");
    o.has_state = true;
    o.state = CONFIG_STATE_ON;
    strcpy(o.state_text, "2x");
    config_key_apply_overlay(&o, &k);
    CHECK(k.state == CONFIG_STATE_ON && !strcmp(k.state_text, "2x") && !strcmp(k.label, "Light"), "state overlay");
    o.state = CONFIG_STATE_UNKNOWN;
    o.state_text[0] = 0;
    config_key_apply_overlay(&o, &k);
    CHECK(k.state == CONFIG_STATE_UNKNOWN && !k.state_text[0], "back to unknown");
    memset(&o, 0, sizeof(o));
    o.has_label = o.has_bg = true;
    strcpy(o.label, "X");
    o.r = 0xf8;
    config_key_from_json(NULL, &k);
    config_key_apply_overlay(&o, &k);
    CHECK(k.present && !strcmp(k.label, "X") && k.bg565 == 0xf800 && k.label_r == 255 && k.icon_r == 255 && k.label_size == CONFIG_LABEL_MEDIUM &&
          k.label_pos == CONFIG_LABEL_CENTER && k.state == CONFIG_STATE_NONE, "overlay on an unconfigured key");
    cJSON_Delete(j);
}

/* ------------------------------------------------------------------ names */
static void test_icon_names(void)
{
    char n32[64], n33[64];
    memset(n32, 'a', 32); strcpy(n32 + 32, ".rgb565");
    memset(n33, 'a', 33); strcpy(n33 + 33, ".rgb565");
    static const struct { const char *s; bool ok; } t[] = {
        { "a.rgb565", true }, { "A_b-9.rgb565", true }, { "0.rgb565", true }, { "-.rgb565", true }, { "_.rgb565", true },
        { ".rgb565", false }, { "a.rgb56", false }, { "a.rgb5655", false }, { "a", false }, { "", false },
        { "a b.rgb565", false }, { "../x.rgb565", false }, { "a/b.rgb565", false }, { "a\\b.rgb565", false },
        { "a.b.rgb565", false }, { "a.rgb565.rgb565", false }, { "a\n.rgb565", false }, { "\xc3\xa9.rgb565", false },
        { "a.RGB565", false }, { "a.rgb565 ", false }, { "a%00.rgb565", false },
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        CHECK(config_icon_name_valid(t[i].s) == t[i].ok, "icon name '%s'", t[i].s);
    }
    CHECK(config_icon_name_valid(n32), "32 char stem is valid");
    CHECK(!config_icon_name_valid(n33), "33 char stem is rejected");
    CHECK(!config_icon_name_valid(NULL), "NULL icon name");
}

static void test_script_names(void)
{
    char n32[64], n33[64];
    memset(n32, 'a', 32); strcpy(n32 + 32, ".be");
    memset(n33, 'a', 33); strcpy(n33 + 33, ".be");
    static const struct { const char *s; bool ok; } t[] = {
        { "a.be", true }, { "main.be", true }, { "A-b_9.be", true }, { "0.be", true },
        { ".be", false }, { "be", false }, { "a.bx", false }, { "a.b", false }, { "a", false }, { "", false },
        { "a b.be", false }, { "a/b.be", false }, { "../a.be", false }, { "a.be.be", false }, { "a.b.be", false },
        { "a\n.be", false }, { "\xc3\xa9.be", false }, { "a.BE", false }, { "a.be ", false },
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        CHECK(script_name_valid(t[i].s) == t[i].ok, "script name '%s'", t[i].s);
    }
    CHECK(script_name_valid(n32), "32 char stem is valid");
    CHECK(!script_name_valid(n33), "33 char stem is rejected");
    CHECK(!script_name_valid(NULL), "NULL script name");
}

static void test_label_enums(void)
{
    static const struct { const char *s; bool ok; uint8_t v; } size_t_[] = {
        { "small", true, 0 }, { "medium", true, 1 }, { "large", true, 2 },
        { "Small", false, 0 }, { "huge", false, 0 }, { "", false, 0 }, { NULL, false, 0 },
    };
    static const struct { const char *s; bool ok; uint8_t v; } pos_t[] = {
        { "top", true, 0 }, { "center", true, 1 }, { "bottom", true, 2 },
        { "Top", false, 0 }, { "middle", false, 0 }, { "", false, 0 }, { NULL, false, 0 },
    };
    for (size_t i = 0; i < sizeof(size_t_) / sizeof(size_t_[0]); i++) {
        uint8_t v = 77;
        bool ok = config_label_size_parse(size_t_[i].s, &v);
        CHECK(ok == size_t_[i].ok && (!ok || v == size_t_[i].v) && (ok || v == 77), "label_size '%s'", size_t_[i].s ? size_t_[i].s : "(null)");
    }
    for (size_t i = 0; i < sizeof(pos_t) / sizeof(pos_t[0]); i++) {
        uint8_t v = 77;
        bool ok = config_label_pos_parse(pos_t[i].s, &v);
        CHECK(ok == pos_t[i].ok && (!ok || v == pos_t[i].v) && (ok || v == 77), "label_pos '%s'", pos_t[i].s ? pos_t[i].s : "(null)");
    }
}

static void test_bar_parse(void)
{
    static const struct { const char *s; bool ok; uint8_t v; } t[] = {
        { "none", true, CONFIG_BAR_NONE }, { "horizontal", true, CONFIG_BAR_HORIZONTAL }, { "vertical", true, CONFIG_BAR_VERTICAL },
        { "", false, 0 }, { "Horizontal", false, 0 }, { "h", false, 0 }, { NULL, false, 0 },
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        uint8_t v = 77;
        bool ok = config_bar_parse(t[i].s, &v);
        CHECK(ok == t[i].ok && (!ok || v == t[i].v) && (ok || v == 77), "bar '%s'", t[i].s ? t[i].s : "(null)");
    }
}

/* ------------------------------------------------------------------ config_validate */
typedef struct { const char *name; const char *json; bool ok; const char *err; } vcase_t;

static esp_err_t reject_bad_type(const cJSON *a, char *err, size_t n)
{
    const cJSON *t = cJSON_GetObjectItem(a, "type");
    if (!cJSON_IsString(t) || strcmp(t->valuestring, "bad") == 0) {
        snprintf(err, n, "unknown or bad type");
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static void run_cases(const vcase_t *c, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        cJSON *j = cJSON_Parse(c[i].json);
        char err[160] = "";
        esp_err_t r = j ? config_validate(j, err, sizeof(err)) : ESP_FAIL;
        CHECK(j != NULL, "case '%s': test JSON does not parse", c[i].name);
        CHECK((r == ESP_OK) == c[i].ok, "case '%s': expected %s, got %d (%s)", c[i].name, c[i].ok ? "ok" : "reject", r, err);
        if (!c[i].ok && c[i].err) {
            CHECK(r == ESP_ERR_INVALID_ARG && strstr(err, c[i].err) != NULL, "case '%s': error '%s' lacks '%s'", c[i].name, err, c[i].err);
        }
        if (c[i].ok) {
            CHECK(err[0] == 0, "case '%s': error text set on success: %s", c[i].name, err);
        }
        cJSON_Delete(j);
    }
}

/* REQ-0005, REQ-0028 */
static void test_validate(void)
{
    config_set_action_validator(NULL);
    static const vcase_t cases[] = {
        { "minimal", "{\"pages\":[{\"name\":\"A\"}]}", true, NULL },
        { "root array", "[]", false, "root must be an object" },
        { "root number", "1", false, "root must be an object" },
        { "root string", "\"x\"", false, "root must be an object" },
        { "no pages", "{}", false, "pages must be" },
        { "pages not array", "{\"pages\":{}}", false, "pages must be" },
        { "pages empty", "{\"pages\":[]}", false, "pages must be" },
        { "brightness 0", "{\"brightness\":0,\"pages\":[{\"name\":\"A\"}]}", true, NULL },
        { "brightness 10", "{\"brightness\":10,\"pages\":[{\"name\":\"A\"}]}", true, NULL },
        { "brightness -1", "{\"brightness\":-1,\"pages\":[{\"name\":\"A\"}]}", false, "brightness" },
        { "brightness 11", "{\"brightness\":11,\"pages\":[{\"name\":\"A\"}]}", false, "brightness" },
        { "brightness string", "{\"brightness\":\"5\",\"pages\":[{\"name\":\"A\"}]}", false, "brightness" },
        { "history 0", "{\"history\":0,\"pages\":[{\"name\":\"A\"}]}", true, NULL },
        { "history 100", "{\"history\":100,\"pages\":[{\"name\":\"A\"}]}", true, NULL },
        { "history 101", "{\"history\":101,\"pages\":[{\"name\":\"A\"}]}", false, "history" },
        { "history -1", "{\"history\":-1,\"pages\":[{\"name\":\"A\"}]}", false, "history" },
        { "history string", "{\"history\":\"10\",\"pages\":[{\"name\":\"A\"}]}", false, "history" },
        { "brightness null", "{\"brightness\":null,\"pages\":[{\"name\":\"A\"}]}", false, "brightness" },
        { "haptic ok", "{\"haptic\":{\"enabled\":true,\"strength\":\"medium\"},\"pages\":[{\"name\":\"A\"}]}", true, NULL },
        { "haptic long off", "{\"haptic\":{\"enabled\":false,\"strength\":\"long\"},\"pages\":[{\"name\":\"A\"}]}", true, NULL },
        { "haptic empty obj", "{\"haptic\":{},\"pages\":[{\"name\":\"A\"}]}", true, NULL },
        { "haptic string", "{\"haptic\":\"on\",\"pages\":[{\"name\":\"A\"}]}", false, "haptic" },
        { "haptic null", "{\"haptic\":null,\"pages\":[{\"name\":\"A\"}]}", false, "haptic" },
        { "haptic enabled number", "{\"haptic\":{\"enabled\":1},\"pages\":[{\"name\":\"A\"}]}", false, "haptic" },
        { "haptic bad strength", "{\"haptic\":{\"strength\":\"huge\"},\"pages\":[{\"name\":\"A\"}]}", false, "haptic" },
        { "haptic strength number", "{\"haptic\":{\"strength\":10},\"pages\":[{\"name\":\"A\"}]}", false, "haptic" },
        { "mqtt ok", "{\"mqtt\":{\"uri\":\"mqtt://h:1883\"},\"pages\":[{\"name\":\"A\"}]}", true, NULL },
        { "mqtt empty obj", "{\"mqtt\":{},\"pages\":[{\"name\":\"A\"}]}", true, NULL },
        { "mqtt string", "{\"mqtt\":\"x\",\"pages\":[{\"name\":\"A\"}]}", false, "mqtt" },
        { "mqtt uri number", "{\"mqtt\":{\"uri\":1},\"pages\":[{\"name\":\"A\"}]}", false, "mqtt" },
        { "active_page ok", "{\"active_page\":1,\"pages\":[{\"name\":\"A\"},{\"name\":\"B\"}]}", true, NULL },
        { "active_page oob", "{\"active_page\":1,\"pages\":[{\"name\":\"A\"}]}", false, "active_page" },
        { "active_page neg", "{\"active_page\":-1,\"pages\":[{\"name\":\"A\"}]}", false, "active_page" },
        { "page not object", "{\"pages\":[1]}", false, "pages[0]" },
        { "page no name", "{\"pages\":[{}]}", false, "pages[0]" },
        { "page name number", "{\"pages\":[{\"name\":5}]}", false, "pages[0]" },
        { "page name 31", "{\"pages\":[{\"name\":\"0123456789012345678901234567890\"}]}", true, NULL },
        { "page name 32", "{\"pages\":[{\"name\":\"01234567890123456789012345678901\"}]}", false, "pages[0]" },
        { "second page bad", "{\"pages\":[{\"name\":\"A\"},{\"nam\":\"B\"}]}", false, "pages[1]" },
        { "keys not array", "{\"pages\":[{\"name\":\"A\",\"keys\":{}}]}", false, "keys must be an array" },
        { "key idx 0", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0}]}]}", true, NULL },
        { "key idx 14", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":14}]}]}", true, NULL },
        { "key idx 15", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":15}]}]}", false, "bad or duplicate index" },
        { "key idx -1", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":-1}]}]}", false, "bad or duplicate index" },
        { "key idx missing", "{\"pages\":[{\"name\":\"A\",\"keys\":[{}]}]}", false, "bad or duplicate index" },
        { "key idx string", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":\"1\"}]}]}", false, "bad or duplicate index" },
        { "key not object", "{\"pages\":[{\"name\":\"A\",\"keys\":[3]}]}", false, "bad or duplicate index" },
        { "key dup idx", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":2},{\"index\":2}]}]}", false, "bad or duplicate index" },
        { "same idx other page", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":2}]},{\"name\":\"B\",\"keys\":[{\"index\":2}]}]}", true, NULL },
        { "key bg ok", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"bg\":\"#00ff00\"}]}]}", true, NULL },
        { "key bg bad", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"bg\":\"green\"}]}]}", false, "bad bg/icon/label" },
        { "key bg number", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"bg\":5}]}]}", false, "bad bg/icon/label" },
        { "key icon ok", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"icon\":\"x.rgb565\"}]}]}", true, NULL },
        { "key icon empty ok", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"icon\":\"\"}]}]}", true, NULL },
        { "key icon traversal", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"icon\":\"../x.rgb565\"}]}]}", false, "bad bg/icon/label" },
        { "key icon no ext", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"icon\":\"x\"}]}]}", false, "bad bg/icon/label" },
        { "key icon number", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"icon\":1}]}]}", false, "bad bg/icon/label" },
        { "key label 47", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"label\":\"01234567890123456789012345678901234567890123456\"}]}]}", true, NULL },
        { "key label 48", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"label\":\"012345678901234567890123456789012345678901234567\"}]}]}", false, "bad bg/icon/label" },
        { "key label number", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"label\":7}]}]}", false, "bad bg/icon/label" },
        { "key label utf8", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"label\":\"\xe3\x81\x82\xe3\x81\x84\"}]}]}", true, NULL },
        { "key label style ok", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"label_color\":\"#102030\",\"label_size\":\"large\",\"label_pos\":\"top\"}]}]}", true, NULL },
        { "key label_color bad", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"label_color\":\"#12\"}]}]}", false, "label_color" },
        { "key label_size bad", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"label_size\":\"xl\"}]}]}", false, "label_size" },
        { "key label_pos bad", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"label_pos\":\"left\"}]}]}", false, "label_pos" },
        { "key label_size number", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"label_size\":1}]}]}", false, "label_size" },
        { "key action not object", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"action\":\"x\"}]}]}", false, "action must be an object" },
        { "key action any object", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"action\":{\"type\":\"bad\"}}]}]}", true, NULL },
        { "button_color ok", "{\"pages\":[{\"name\":\"A\",\"button_color\":\"#00ff80\"}]}", true, NULL },
        { "button_color upper ok", "{\"pages\":[{\"name\":\"A\",\"button_color\":\"#AABBCC\"}]}", true, NULL },
        { "button_color bad", "{\"pages\":[{\"name\":\"A\",\"button_color\":\"red\"}]}", false, "button_color" },
        { "button_color short", "{\"pages\":[{\"name\":\"A\",\"button_color\":\"#fff\"}]}", false, "button_color" },
        { "button_color no hash", "{\"pages\":[{\"name\":\"A\",\"button_color\":\"00ff80\"}]}", false, "button_color" },
        { "button_color number", "{\"pages\":[{\"name\":\"A\",\"button_color\":5}]}", false, "button_color" },
        { "button_color null", "{\"pages\":[{\"name\":\"A\",\"button_color\":null}]}", false, "button_color" },
        { "button_color 2nd page bad", "{\"pages\":[{\"name\":\"A\"},{\"name\":\"B\",\"button_color\":\"#12345g\"}]}", false, "pages[1].button_color" },
        { "legacy buttons still accepted", "{\"pages\":[{\"name\":\"A\",\"buttons\":[{\"index\":0,\"color\":\"#FF0000\",\"action\":{\"type\":\"x\"}}]}]}", true, NULL },
        { "knobs not array", "{\"pages\":[{\"name\":\"A\",\"knobs\":1}]}", false, "knobs must be an array" },
        { "knob idx 0", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":0}]}]}", true, NULL },
        { "knob idx 6", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":6}]}]}", true, NULL },
        { "knob idx 7", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":7}]}]}", false, "bad or duplicate index" },
        { "knob dup", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1},{\"index\":1}]}]}", false, "bad or duplicate index" },
        { "side: all fields", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"label\":\"Vol\",\"icon\":\"vol.rgb565\",\"bg\":\"#102030\",\"label_color\":\"#FFFFFF\",\"label_size\":\"small\",\"label_pos\":\"top\",\"bar\":\"vertical\"}]}]}", true, NULL },
        { "side: right column knob 6", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":6,\"label\":\"R\",\"bg\":\"#000000\"}]}]}", true, NULL },
        { "side: with actions", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":4,\"label\":\"X\",\"cw\":{},\"ccw\":{}}]}]}", true, NULL },
        { "side: bar none", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"bar\":\"none\"}]}]}", true, NULL },
        { "side: empty icon", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"icon\":\"\"}]}]}", true, NULL },
        { "side: label 47 bytes", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"label\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}]}]}", true, NULL },
        { "side: label 48 bytes", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"label\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}]}]}", false, "bad bg/icon/label" },
        { "side: label not string", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"label\":5}]}]}", false, "bad bg/icon/label" },
        { "side: bad bg", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"bg\":\"red\"}]}]}", false, "bad bg/icon/label" },
        { "side: bg not string", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"bg\":16}]}]}", false, "bad bg/icon/label" },
        { "side: bad icon name", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"icon\":\"../x.rgb565\"}]}]}", false, "bad bg/icon/label" },
        { "side: icon without ext", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"icon\":\"vol\"}]}]}", false, "bad bg/icon/label" },
        { "repeat step", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"repeat\":\"step\"}]}]}", true, NULL },
        { "repeat once", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"repeat\":\"once\",\"cw\":{}}]}]}", true, NULL },
        { "repeat bad", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"repeat\":\"twice\"}]}]}", false, "bad repeat" },
        { "repeat not string", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"repeat\":1}]}]}", false, "bad repeat" },
        { "side: bad label_color", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"label_color\":\"#12\"}]}]}", false, "bad label_color" },
        { "side: bad label_size", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"label_size\":\"huge\"}]}]}", false, "bad label_color" },
        { "side: bad label_pos", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"label_pos\":\"left\"}]}]}", false, "bad label_color" },
        { "side: bad bar", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"bar\":\"diagonal\"}]}]}", false, "bar (none|horizontal|vertical)" },
        { "side: bar not string", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"bar\":1}]}]}", false, "bar (none|horizontal|vertical)" },
        { "side: knob 0 has no side screen", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":0,\"label\":\"CT\"}]}]}", false, "knob index 1..6" },
        { "knob cw ccw press", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"cw\":{},\"ccw\":{},\"press\":{}}]}]}", true, NULL },
        { "knob press not object", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"press\":5}]}]}", false, "action must be an object" },
        { "buttons not array", "{\"pages\":[{\"name\":\"A\",\"buttons\":{}}]}", false, "buttons must be an array" },
        { "button idx 7", "{\"pages\":[{\"name\":\"A\",\"buttons\":[{\"index\":7,\"color\":\"#ff0000\"}]}]}", true, NULL },
        { "button idx 8", "{\"pages\":[{\"name\":\"A\",\"buttons\":[{\"index\":8}]}]}", false, "bad index/color" },
        { "button dup", "{\"pages\":[{\"name\":\"A\",\"buttons\":[{\"index\":1},{\"index\":1}]}]}", false, "bad index/color" },
        { "button color bad", "{\"pages\":[{\"name\":\"A\",\"buttons\":[{\"index\":1,\"color\":\"#GGGGGG\"}]}]}", false, "bad index/color" },
        { "button color number", "{\"pages\":[{\"name\":\"A\",\"buttons\":[{\"index\":1,\"color\":1}]}]}", false, "bad index/color" },
        { "button action not object", "{\"pages\":[{\"name\":\"A\",\"buttons\":[{\"index\":1,\"action\":[]}]}]}", false, "action must be an object" },
        { "default-like config",
          "{\"brightness\":6,\"history\":10,\"active_page\":0,\"mqtt\":{\"uri\":\"\"},\"pages\":[{\"name\":\"Home\",\"keys\":[{\"index\":0,\"bg\":\"#0050A0\",\"label\":\"Page 2\","
          "\"action\":{\"type\":\"page\",\"page\":1}}],\"knobs\":[],\"buttons\":[{\"index\":0,\"color\":\"#FF0000\"}]},{\"name\":\"Second\",\"keys\":[],\"knobs\":[],\"buttons\":[]}]}", true, NULL },
    };
    run_cases(cases, sizeof(cases) / sizeof(cases[0]));

    /* page-count limit built programmatically */
    for (int n = CONFIG_MAX_PAGES; n <= CONFIG_MAX_PAGES + 1; n++) {
        char *buf = malloc(64 + (size_t)n * 16);
        char *p = buf + sprintf(buf, "{\"pages\":[");
        for (int i = 0; i < n; i++) {
            p += sprintf(p, "%s{\"name\":\"p\"}", i ? "," : "");
        }
        strcpy(p, "]}");
        cJSON *j = cJSON_Parse(buf);
        char err[96] = "";
        CHECK((config_validate(j, err, sizeof(err)) == ESP_OK) == (n == CONFIG_MAX_PAGES), "%d pages -> %s", n, err);
        cJSON_Delete(j);
        free(buf);
    }
    /* NULL err buffer must not crash */
    cJSON *j = cJSON_Parse("{}");
    CHECK(config_validate(j, NULL, 0) == ESP_ERR_INVALID_ARG, "validate with NULL err");
    cJSON_Delete(j);
    CHECK(config_validate(NULL, NULL, 0) == ESP_ERR_INVALID_ARG, "validate(NULL)");
    /* error text is truncated, never overflowing the caller's buffer */
    j = cJSON_Parse("{\"pages\":[{\"name\":5}]}");
    char tiny[8];
    memset(tiny, 'x', sizeof(tiny));
    CHECK(config_validate(j, tiny, 4) == ESP_ERR_INVALID_ARG && tiny[3] == 0 && tiny[4] == 'x', "err truncation");
    cJSON_Delete(j);

    /* the registered action validator runs for keys, knobs and buttons, and its reason is prefixed with the location */
    config_set_action_validator(reject_bad_type);
    static const vcase_t av[] = {
        { "validator key ok", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"action\":{\"type\":\"page\"}}]}]}", true, NULL },
        { "validator key bad", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"action\":{\"type\":\"bad\"}}]}]}", false, "pages[0].keys: unknown or bad type" },
        { "validator knob cw bad", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"cw\":{\"type\":\"bad\"}}]}]}", false, "pages[0].knobs: unknown or bad type" },
        { "validator knob press ok", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"press\":{\"type\":\"x\"}}]}]}", true, NULL },
        { "validator button bad", "{\"pages\":[{\"name\":\"A\",\"buttons\":[{\"index\":1,\"action\":{}}]}]}", false, "pages[0].buttons: unknown or bad type" },
        { "validator on page 2", "{\"pages\":[{\"name\":\"A\"},{\"name\":\"B\",\"keys\":[{\"index\":0,\"action\":{\"type\":\"bad\"}}]}]}", false, "pages[1].keys" },
    };
    run_cases(av, sizeof(av) / sizeof(av[0]));
    /* "dial": a service_dial object on a knob 1..6; the content goes through the same validator */
    static const vcase_t dv[] = {
        { "dial ok", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"dial\":{\"type\":\"service_dial\",\"service\":\"s\"}}]}]}", true, NULL },
        { "dial + side screen fields", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":6,\"label\":\"V\",\"bar\":\"none\",\"dial\":{\"type\":\"service_dial\"}}]}]}", true, NULL },
        { "dial wrong type", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"dial\":{\"type\":\"http\"}}]}]}", false, "service_dial" },
        { "dial not object", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"dial\":5}]}]}", false, "service_dial" },
        { "dial no type", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"dial\":{}}]}]}", false, "service_dial" },
        { "dial knob 0", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":0,\"dial\":{\"type\":\"service_dial\"}}]}]}", false, "knob index 1..6" },
        { "service_dial is no key action", "{\"pages\":[{\"name\":\"A\",\"keys\":[{\"index\":0,\"action\":{\"type\":\"service_dial\",\"service\":\"s\"}}]}]}", false, "only allowed as knobs[].dial" },
        { "service_dial is no knob cw action", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":1,\"cw\":{\"type\":\"service_dial\"}}]}]}", false, "only allowed as knobs[].dial" },
        { "dial content goes through the validator", "{\"pages\":[{\"name\":\"A\",\"knobs\":[{\"index\":2,\"dial\":{\"type\":\"service_dial\",\"service\":\"bad\"}}]}]}", true, NULL },
    };
    run_cases(dv, sizeof(dv) / sizeof(dv[0]));
    config_set_action_validator(NULL);
}

/* ------------------------------------------------------------------ JSON depth guard */
static char *nested(char open, char close, int depth)
{
    char *s = malloc((size_t)depth * 2 + 1);
    memset(s, open, (size_t)depth);
    memset(s + depth, close, (size_t)depth);
    s[depth * 2] = 0;
    return s;
}

/* REQ-0011 */
static void test_depth(void)
{
    static const struct { const char *s; int max; bool ok; } t[] = {
        { "", 16, true }, { "1", 16, true }, { "[]", 1, true }, { "[[]]", 1, false }, { "[[]]", 2, true }, { "{\"a\":{\"b\":[1]}}", 3, true },
        { "{\"a\":{\"b\":[1]}}", 2, false },
        { "[],[],[]", 1, true },                             /* siblings do not accumulate */
        { "\"[[[[[[[[[[\"", 1, true },                        /* brackets inside strings ignored */
        { "[\"]]]]\",[\"[[[\"]]", 2, true },
        { "[\"\\\"[[[[[\"]", 1, true },                        /* escaped quote keeps the string open */
        { "[\"\\\\\",[[]]]", 2, false },                      /* \\ then closing quote: string ended, nesting counted again */
        { "[\"\\\\\",[]]", 2, true },
        { "]]]]]]]]]]]]]]]]]]]]]]]]", 1, true },             /* stray closers never underflow ... */
        { "]]]][[", 2, true },                                /* ... so they cannot hide later nesting */
        { "]]]][[[", 2, false },
        { "{\"k\":\"unterminated [[[[[", 1, true },           /* unterminated string: rest ignored */
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        CHECK(config_json_depth_ok(t[i].s, strlen(t[i].s), t[i].max) == t[i].ok, "depth '%s' max %d", t[i].s, t[i].max);
    }
    CHECK(!config_json_depth_ok(NULL, 0, 16), "depth NULL");
    CHECK(config_json_depth_ok("[[[[", 2, 2), "len limits the scan");
    CHECK(!config_json_depth_ok("[[[[", 4, 3), "len covers the scan");
    CHECK(config_json_depth_ok("[[\0[[[[", 7, 2), "scan stops at NUL");

    char *s = nested('[', ']', CONFIG_JSON_MAX_DEPTH);
    CHECK(config_json_depth_ok(s, strlen(s), CONFIG_JSON_MAX_DEPTH), "exactly max depth is accepted");
    free(s);
    s = nested('[', ']', CONFIG_JSON_MAX_DEPTH + 1);
    CHECK(!config_json_depth_ok(s, strlen(s), CONFIG_JSON_MAX_DEPTH), "max+1 is rejected");
    free(s);
    s = nested('[', ' ', 1000000); /* a million opening brackets: iterative, no stack growth */
    CHECK(!config_json_depth_ok(s, strlen(s), CONFIG_JSON_MAX_DEPTH), "1e6 brackets rejected without recursion");
    free(s);

    /* limited parse */
    char err[64] = "";
    cJSON *j = config_json_parse_limited("{\"a\":[1,2,{\"b\":null}]}", err, sizeof(err));
    CHECK(j != NULL && err[0] == 0, "valid doc parses");
    cJSON_Delete(j);
    s = nested('[', ']', 200);
    j = config_json_parse_limited(s, err, sizeof(err));
    CHECK(j == NULL && strstr(err, "nesting") != NULL, "200-deep doc rejected before parsing: '%s'", err);
    free(s);
    err[0] = 0;
    CHECK(config_json_parse_limited("{oops", err, sizeof(err)) == NULL && strstr(err, "parse") != NULL, "garbage: '%s'", err);
    CHECK(config_json_parse_limited(NULL, err, sizeof(err)) == NULL, "NULL text");
    CHECK(config_json_parse_limited("{oops", NULL, 0) == NULL, "NULL err buffer");
}

/* ------------------------------------------------------------------ saved_at (REQ-0033) */
static void test_saved_at(void)
{
    static const time_t T1 = 1766366000, T2 = 1766369600;
    cJSON *old = cJSON_Parse("{\"brightness\":5,\"pages\":[]}");
    cJSON *j = cJSON_Parse("{\"brightness\":6,\"pages\":[],\"saved_at\":1}");
    CHECK(config_saved_at_of(old) == 0 && config_saved_at_of(j) == 0 && config_saved_at_of(NULL) == 0, "unknown");
    CHECK(!config_stamp_saved(j, old, T1) && config_saved_at_of(j) == T1, "changed: the time of this save, not what the client sent");
    char *t = cJSON_PrintUnformatted(j);
    CHECK(t && strstr(t, "\"saved_at\":1766366000}"), "printed as an integer: %s", t ? t : "(null)");
    free(t);
    cJSON_Delete(old);
    old = j;

    j = cJSON_Parse("{\"pages\":[],\"brightness\":6}");
    CHECK(config_stamp_saved(j, old, T2) && config_saved_at_of(j) == T1, "unchanged: the time stays");
    CHECK(!config_stamp_saved(j, NULL, T2) && config_saved_at_of(j) == T2, "nothing to compare with");
    CHECK(config_stamp_saved(j, old, 0) && config_saved_at_of(j) == T1, "unchanged and unknown time");
    cJSON_ReplaceItemInObject(j, "brightness", cJSON_CreateNumber(7));
    CHECK(!config_stamp_saved(j, old, 0) && !cJSON_GetObjectItem(j, "saved_at"), "changed at an unknown time: no old time stays");
    cJSON_Delete(old);
    old = j;
    j = cJSON_Duplicate(old, true);
    CHECK(config_stamp_saved(j, old, T2) && !cJSON_GetObjectItem(j, "saved_at"), "unchanged without a time");
    cJSON_Delete(j);
    cJSON_Delete(old);

    /* the key written in another case on a PC */
    old = cJSON_Parse("{\"b\":1,\"Saved_At\":1766366000}");
    j = cJSON_Parse("{\"b\":1}");
    CHECK(config_stamp_saved(j, old, T2) && config_saved_at_of(j) == T1, "unchanged, key in another case");
    cJSON_Delete(j);
    j = cJSON_Parse("{\"b\":2}");
    CHECK(!config_stamp_saved(j, old, T2) && config_saved_at_of(j) == T2, "changed, key in another case");
    cJSON_Delete(j);
    cJSON_Delete(old);

    /* sent twice */
    old = cJSON_Parse("{\"b\":1,\"saved_at\":1766000000}");
    j = cJSON_Parse("{\"b\":2,\"saved_at\":1700000000,\"Saved_At\":1700000001,\"saved_at\":6}");
    CHECK(!config_stamp_saved(j, old, T1) && config_saved_at_of(j) == T1 && cJSON_GetArraySize(j) == 2, "sent several times");
    cJSON_Delete(j);
    j = cJSON_Parse("{\"b\":2,\"saved_at\":1700000000,\"saved_at\":1700000001}");
    CHECK(!config_stamp_saved(j, NULL, 0) && cJSON_GetArraySize(j) == 1, "sent twice, unknown time");
    cJSON_Delete(j);
    cJSON_Delete(old);

    /* edited on a PC: never a wrong date, and never a reason to refuse the settings */
    static const char *const odd[] = { "{\"saved_at\":\"x\"}", "{\"saved_at\":-1}", "{\"saved_at\":1766366000000}", "{\"saved_at\":0}",
                                       "{\"saved_at\":null}", "[]" };
    for (size_t i = 0; i < sizeof(odd) / sizeof(odd[0]); i++) {
        j = cJSON_Parse(odd[i]);
        CHECK(j && config_saved_at_of(j) == 0, "odd time '%s'", odd[i]);
        cJSON_Delete(j);
    }
    char err[96] = "";
    j = cJSON_Parse("{\"saved_at\":\"x\",\"pages\":[{\"name\":\"a\"}]}");
    CHECK(config_validate(j, err, sizeof(err)) == ESP_OK, "validated: %s", err);
    cJSON_Delete(j);
}

/* ------------------------------------------------------------------ side-screen overlay arguments + merge */
static void test_knob_overlay(void)
{
    const double inf = 1.0 / 0.0, nan_ = 0.0 / 0.0;
    /* knob repeat: step = |delta| capped, once = 1 */
    CHECK(config_knob_repeat_count(0, false) == 0 && config_knob_repeat_count(0, true) == 0, "no step -> no run");
    CHECK(config_knob_repeat_count(1, false) == 1 && config_knob_repeat_count(-1, false) == 1, "one step");
    CHECK(config_knob_repeat_count(3, false) == 3 && config_knob_repeat_count(-3, false) == 3, "step: |delta| runs");
    CHECK(config_knob_repeat_count(50, false) == CONFIG_KNOB_REPEAT_MAX && config_knob_repeat_count(-128, false) == CONFIG_KNOB_REPEAT_MAX, "step: capped");
    CHECK(config_knob_repeat_count(7, true) == 1 && config_knob_repeat_count(-7, true) == 1, "once: one run");
    {
        bool o = true;
        CHECK(config_repeat_parse("step", &o) && !o && config_repeat_parse("once", &o) && o, "repeat parse");
        CHECK(!config_repeat_parse("Step", &o) && !config_repeat_parse("", &o) && !config_repeat_parse(NULL, &o), "repeat parse rejects");
    }
    /* config_knob_value_valid: NaN value, empty/inverted range, infinities, overflowing span */
    CHECK(config_knob_value_valid(5, 0, 10), "plain");
    CHECK(config_knob_value_valid(-5, -10, -1), "negative range");
    CHECK(config_knob_value_valid(50, 0, 10), "value outside the range is fine (the bar clamps)");
    CHECK(config_knob_value_valid(inf, 0, 10), "infinite value is allowed (shown as --)");
    CHECK(!config_knob_value_valid(nan_, 0, 10), "NaN value");
    CHECK(!config_knob_value_valid(1, nan_, 10) && !config_knob_value_valid(1, 0, nan_), "NaN bound");
    CHECK(!config_knob_value_valid(1, 5, 5), "lo == hi");
    CHECK(!config_knob_value_valid(1, 10, 0), "inverted");
    CHECK(config_knob_value_valid(0, -5e299, 5e299), "span 1e300 exactly fits");
    CHECK(!config_knob_value_valid(0, -1e300, 1e300), "span 2e300 overflows the bar maths");
    CHECK(!config_knob_value_valid(0, -inf, 10) && !config_knob_value_valid(0, 0, inf), "infinite bound -> span inf");
    CHECK(!config_knob_value_valid(0, -1.7e308, 1.7e308), "span overflows to inf");

    /* config_knob_label_valid: 47/48 bytes, icon names, NULL */
    char l47[48], l48[49];
    memset(l47, 'a', 47); l47[47] = 0;
    memset(l48, 'a', 48); l48[48] = 0;
    config_knob_label_ov_t ov;
    memset(&ov, 0, sizeof(ov));
    CHECK(!config_knob_label_valid(NULL), "NULL ov");
    CHECK(config_knob_label_valid(&ov), "all unset");
    ov.label = l47;
    CHECK(config_knob_label_valid(&ov), "47 bytes");
    ov.label = l48;
    CHECK(!config_knob_label_valid(&ov), "48 bytes");
    ov.label = "";
    CHECK(config_knob_label_valid(&ov), "empty label clears");
    ov.label = NULL;
    ov.icon = "";
    CHECK(config_knob_label_valid(&ov), "icon '' removes");
    ov.icon = "a.rgb565";
    CHECK(config_knob_label_valid(&ov), "valid icon");
    ov.icon = "../x.rgb565";
    CHECK(!config_knob_label_valid(&ov), "path in icon name");
    ov.icon = "noext";
    CHECK(!config_knob_label_valid(&ov), "icon without extension");
    ov.icon = "a b.rgb565";
    CHECK(!config_knob_label_valid(&ov), "space in icon name");

    /* ids and pages */
    CHECK(!config_knob_id_valid(0) && config_knob_id_valid(1) && config_knob_id_valid(6) && !config_knob_id_valid(7) &&
          !config_knob_id_valid(-1), "knob ids 1..6");
    CHECK(!config_overlay_page_valid(-1) && config_overlay_page_valid(0) && config_overlay_page_valid(CONFIG_MAX_PAGES - 1) &&
          !config_overlay_page_valid(CONFIG_MAX_PAGES), "page range");

    /* defaults */
    config_knob_disp_t d;
    config_knob_disp_init(&d);
    CHECK(!d.present && d.label_r == 255 && d.label_g == 255 && d.label_b == 255 && d.label_size == CONFIG_LABEL_SMALL &&
          d.label_pos == CONFIG_LABEL_CENTER && d.bar == CONFIG_BAR_HORIZONTAL && !d.has_value && !d.label[0], "defaults");

    /* configured part */
    config_knob_from_json(NULL, &d);
    CHECK(!d.present, "no entry");
    cJSON *k = cJSON_Parse("{\"index\":3}");
    config_knob_from_json(k, &d);
    CHECK(!d.present, "entry without display fields stays blank");
    cJSON_Delete(k);
    k = cJSON_Parse("{\"index\":3,\"label\":\"Vol\",\"icon\":\"v.rgb565\",\"bg\":\"#102030\",\"label_color\":\"#ff8000\","
                    "\"label_size\":\"large\",\"label_pos\":\"top\",\"bar\":\"vertical\"}");
    config_knob_from_json(k, &d);
    CHECK(d.present && !strcmp(d.label, "Vol") && !strcmp(d.icon, "v.rgb565") && d.bg565 == config_rgb565(0x10, 0x20, 0x30) &&
          d.label_r == 0xff && d.label_g == 0x80 && d.label_b == 0 && d.label_size == CONFIG_LABEL_LARGE &&
          d.label_pos == CONFIG_LABEL_TOP && d.bar == CONFIG_BAR_VERTICAL, "all fields parsed");
    cJSON_Delete(k);
    config_knob_disp_init(&d);
    k = cJSON_Parse("{\"bar\":\"none\",\"label\":5,\"bg\":\"red\",\"label_size\":\"huge\"}");   /* wrong types / bad values: defaults stay */
    config_knob_from_json(k, &d);
    CHECK(d.present && d.bar == CONFIG_BAR_NONE && !d.label[0] && d.bg565 == 0 && d.label_size == CONFIG_LABEL_SMALL,
          "bad values keep defaults");
    cJSON_Delete(k);

    /* overlay storage + merge on top of the configuration */
    knob_overlay_t o;
    memset(&o, 0, sizeof(o));
    config_knob_disp_init(&d);
    config_knob_apply_overlay(NULL, &d);
    config_knob_apply_overlay(&o, &d);
    CHECK(!d.present, "empty overlay changes nothing");

    k = cJSON_Parse("{\"label\":\"Vol\",\"icon\":\"v.rgb565\",\"bg\":\"#102030\"}");
    config_knob_from_json(k, &d);
    cJSON_Delete(k);
    memset(&ov, 0, sizeof(ov));
    ov.has_bg = true;
    ov.bg[0] = 0xf8; ov.bg[1] = 0; ov.bg[2] = 0;
    config_knob_overlay_set_label(&o, &ov);     /* colour only: label and icon stay */
    config_knob_apply_overlay(&o, &d);
    CHECK(d.present && !strcmp(d.label, "Vol") && !strcmp(d.icon, "v.rgb565") && d.bg565 == 0xf800 && !d.has_value,
          "bg-only overlay keeps configured label/icon");
    memset(&ov, 0, sizeof(ov));
    ov.label = "";
    ov.icon = "";
    config_knob_overlay_set_label(&o, &ov);     /* "" clears the label / icon */
    config_knob_apply_overlay(&o, &d);
    CHECK(!d.label[0] && !d.icon[0] && d.bg565 == 0xf800, "empty label and icon clear");
    memset(&ov, 0, sizeof(ov));
    ov.label = "Bass";
    ov.icon = "b.rgb565";
    ov.has_fg = true;
    ov.fg[0] = 1; ov.fg[1] = 2; ov.fg[2] = 3;
    config_knob_overlay_set_label(&o, &ov);
    config_knob_overlay_set_value(&o, 30, 0, 100);
    config_knob_apply_overlay(&o, &d);
    CHECK(!strcmp(d.label, "Bass") && !strcmp(d.icon, "b.rgb565") && d.label_r == 1 && d.label_g == 2 && d.label_b == 3 &&
          d.has_value && d.value == 30 && d.vmin == 0 && d.vmax == 100, "label/icon/fg/value overlay wins over config");
    /* value only: a blank configured screen becomes present */
    memset(&o, 0, sizeof(o));
    config_knob_disp_init(&d);
    config_knob_overlay_set_value(&o, -3, -10, 10);
    config_knob_apply_overlay(&o, &d);
    CHECK(d.present && d.has_value && d.value == -3 && d.vmin == -10 && d.vmax == 10 && !d.label[0], "value-only overlay");
    /* 47-byte label survives the copy, terminated */
    memset(&o, 0, sizeof(o));
    memset(&ov, 0, sizeof(ov));
    ov.label = l47;
    config_knob_overlay_set_label(&o, &ov);
    config_knob_disp_init(&d);
    config_knob_apply_overlay(&o, &d);
    CHECK(strlen(d.label) == 47 && !strcmp(d.label, l47), "47-byte label");
    /* config_knob_overlay_show replaces everything (label and value) in one step */
    config_knob_overlay_set_value(&o, 5, 0, 10);
    config_knob_overlay_show(&o, "Mode\nText", false, 0, 0, 0);
    config_knob_disp_init(&d);
    config_knob_apply_overlay(&o, &d);
    CHECK(d.present && !strcmp(d.label, "Mode\nText") && !d.has_value, "show: label only, value dropped");
    config_knob_overlay_show(&o, NULL, true, 45, 0, 100);
    config_knob_disp_init(&d);
    config_knob_apply_overlay(&o, &d);
    CHECK(d.has_value && d.value == 45 && d.vmax == 100 && !d.label[0], "show: NULL label, value");
}

static bool led_is(const uint8_t led[3], uint8_t r, uint8_t g, uint8_t b)
{
    return led[0] == r && led[1] == g && led[2] == b;
}

static void test_page_buttons(void)
{
    uint8_t out[CONFIG_BUTTON_COUNT][3];
    uint8_t r, g, b;

    /* palette */
    CHECK(config_default_button_color(0, &r, &g, &b) && led_is((uint8_t[]){ r, g, b }, 255, 255, 255), "page 0 default is white");
    CHECK(!config_default_button_color(8, &r, &g, &b) && !config_default_button_color(-1, &r, &g, &b), "no default beyond 0..7");
    for (int i = 0; i < CONFIG_BUTTON_COUNT; i++) {
        for (int j = i + 1; j < CONFIG_BUTTON_COUNT; j++) {
            uint8_t r2, g2, b2;
            config_default_button_color(i, &r, &g, &b);
            config_default_button_color(j, &r2, &g2, &b2);
            CHECK(!(r == r2 && g == g2 && b == b2), "palette colours %d/%d distinct", i, j);
        }
    }

    /* dimming: 25%, non-zero channels keep a minimum, zero stays zero */
    r = 200; g = 100; b = 0;
    config_button_dim(&r, &g, &b);
    CHECK(r == 50 && g == 25 && b == 0, "dim 200,100,0 -> %d,%d,%d", r, g, b);
    r = 20; g = 4; b = 0;
    config_button_dim(&r, &g, &b);
    CHECK(r == 16 && g == 4 && b == 0, "dark colour keeps a visible minimum: %d,%d,%d", r, g, b);
    r = g = b = 0;
    config_button_dim(&r, &g, &b);
    CHECK(r == 0 && g == 0 && b == 0, "black stays black");

    /* a single page: button 0 lit (active, full), the rest off */
    config_page_button_leds(1, 0, NULL, NULL, out);
    CHECK(led_is(out[0], 255, 255, 255), "1 page: button 0 full white");
    for (int i = 1; i < CONFIG_BUTTON_COUNT; i++) {
        CHECK(led_is(out[i], 0, 0, 0), "1 page: button %d off", i);
    }

    /* 3 pages, active 1: active full, others dimmed, no-page buttons off */
    config_page_button_leds(3, 1, NULL, NULL, out);
    CHECK(led_is(out[1], 255, 0, 0), "active page 1 full red");
    CHECK(led_is(out[0], 63, 63, 63), "inactive page 0 dimmed white (255*25/100)");
    CHECK(led_is(out[2], 0, 50, 0), "inactive page 2 dimmed green");
    CHECK(led_is(out[3], 0, 0, 0) && led_is(out[7], 0, 0, 0), "buttons beyond the page count are off");

    /* explicit colours, defaults for the missing ones */
    config_rgb_opt_t pc[CONFIG_BUTTON_COUNT] = { { true, 10, 200, 40 }, { false, 0, 0, 0 }, { true, 0, 0, 255 } };
    config_page_button_leds(3, 0, pc, NULL, out);
    CHECK(led_is(out[0], 10, 200, 40), "explicit colour, active -> full");
    CHECK(led_is(out[1], 63, 0, 0), "missing button_color -> default red, dimmed");
    CHECK(led_is(out[2], 0, 0, 63), "explicit blue dimmed, zero channels stay zero");

    /* more than 8 pages: only buttons 0..7 exist, the active page may be unreachable */
    config_page_button_leds(12, 9, NULL, NULL, out);
    for (int i = 0; i < CONFIG_BUTTON_COUNT; i++) {
        config_default_button_color(i, &r, &g, &b);
        config_button_dim(&r, &g, &b);
        CHECK(led_is(out[i], r, g, b), "12 pages, active 9: button %d dimmed", i);
    }
    config_page_button_leds(12, 7, NULL, NULL, out);
    CHECK(led_is(out[7], 255, 100, 0), "12 pages, active 7: button 7 full orange");
    config_page_button_leds(8, 4, NULL, NULL, out);
    CHECK(led_is(out[4], 255, 200, 0) && !led_is(out[3], 0, 0, 0), "exactly 8 pages");

    /* script overlay wins: over an active page, an inactive page and a button without a page */
    config_rgb_opt_t ov[CONFIG_BUTTON_COUNT] = { { true, 1, 2, 3 }, { 0 }, { true, 9, 9, 9 }, { 0 }, { true, 5, 6, 7 } };
    config_page_button_leds(3, 0, NULL, ov, out);
    CHECK(led_is(out[0], 1, 2, 3), "overlay over the active page");
    CHECK(led_is(out[1], 63, 0, 0), "no overlay: dimmed page colour");
    CHECK(led_is(out[2], 9, 9, 9), "overlay over an inactive page");
    CHECK(led_is(out[4], 5, 6, 7), "overlay on a button without a page");
    CHECK(led_is(out[3], 0, 0, 0), "no overlay, no page: off");
    ov[0].has = false;
    config_page_button_leds(3, 0, NULL, ov, out);
    CHECK(led_is(out[0], 255, 255, 255), "clearing the overlay restores the page colour");
    /* an overlay of black turns a lit button off */
    config_rgb_opt_t ov2[CONFIG_BUTTON_COUNT] = { { true, 0, 0, 0 } };
    config_page_button_leds(2, 0, NULL, ov2, out);
    CHECK(led_is(out[0], 0, 0, 0), "black overlay switches the LED off");

    /* degenerate: no pages (never valid) -> all off */
    config_page_button_leds(0, 0, NULL, NULL, out);
    for (int i = 0; i < CONFIG_BUTTON_COUNT; i++) {
        CHECK(led_is(out[i], 0, 0, 0), "0 pages: off");
    }
}

/* ------------------------------------------------------------------ REQ-0043: the settings of a card without a config.json */
/* Width of a label at 14 px: the advance widths of the built-in font (Montserrat 14, no kerning) from ' ' to '~' */
static int label_width(const char *s)
{
    static const uint8_t adv[95] = {
        4, 4, 6, 10, 9, 12, 10, 3, 5, 5, 6, 8, 3, 5, 3, 5, 9, 5, 8, 8, 9, 8, 9, 8, 9, 9, 3, 3, 8, 8, 8, 8,
        15, 10, 11, 10, 12, 9, 9, 11, 11, 4, 7, 10, 8, 13, 11, 12, 10, 12, 10, 9, 8, 11, 10, 16, 9, 9, 9, 5, 5, 5, 8, 7,
        8, 8, 10, 8, 10, 9, 5, 10, 10, 4, 4, 9, 4, 15, 10, 9, 10, 10, 6, 7, 6, 10, 8, 13, 8, 8, 7, 5, 4, 5, 8,
    };
    int w = 0;
    for (; *s; s++) {
        w += *s >= ' ' && *s <= '~' ? adv[*s - ' '] : 1000;
    }
    return w;
}

/* An icon this firmware has, a label that fits into one line, and an action: nothing on the first screen is empty or a bare word */
static void default_entry(const cJSON *e, const char *page, const char *kind)
{
    const int index = cJSON_GetObjectItem(e, "index")->valueint;
    const cJSON *action = cJSON_GetObjectItem(e, "action");
    if (action && !strcmp(kind, "keys") && cJSON_IsString(cJSON_GetObjectItem(action, "op")) &&
        !strcmp(cJSON_GetObjectItem(action, "op")->valuestring, "now_playing")) {
        return; /* draws the cover and the title itself */
    }
    const char *icon = cJSON_GetStringValue(cJSON_GetObjectItem(e, "icon"));
    const char *name = icon ? config_icon_builtin(icon) : NULL;
    CHECK(name && builtin_icon_find(name), "%s %s %d: unknown icon '%s'", page, kind, index, icon ? icon : "(null)");
    const char *label = cJSON_GetStringValue(cJSON_GetObjectItem(e, "label"));
    CHECK(label && *label, "%s %s %d: no label", page, kind, index);
    /* what render.c leaves for text: KEY_EDGE and SIDE_EDGE on both sides */
    CHECK(label_width(label ? label : "") <= (!strcmp(kind, "keys") ? 90 - 2 * 7 : 60 - 2 * 7), "%s %s %d: '%s' is too long", page, kind, index, label ? label : "");
    const bool does = action || cJSON_GetObjectItem(e, "dial") || (cJSON_GetObjectItem(e, "cw") && cJSON_GetObjectItem(e, "ccw"));
    CHECK(does, "%s %s %d: does nothing", page, kind, index);
}

static void test_default_config(void)
{
    char err[128] = "";
    cJSON *j = cJSON_Parse(DEFAULT_CONFIG);
    CHECK(j && config_validate(j, err, sizeof(err)) == ESP_OK, "the default settings are valid: %s", err);
    const cJSON *p, *e;
    int pages = 0;
    cJSON_ArrayForEach(p, cJSON_GetObjectItem(j, "pages")) {
        const char *page = cJSON_GetStringValue(cJSON_GetObjectItem(p, "name"));
        pages++;
        CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(p, "knobs")) == 6, "%s: a use for every knob", page);
        cJSON_ArrayForEach(e, cJSON_GetObjectItem(p, "keys")) {
            default_entry(e, page, "keys");
        }
        cJSON_ArrayForEach(e, cJSON_GetObjectItem(p, "knobs")) {
            default_entry(e, page, "knobs");
        }
    }
    CHECK(pages == 4 && cJSON_GetArraySize(cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(j, "pages"), 0), "keys")) == 12,
          "4 pages, and a full first one");
    CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(j, "mqtt"), "uri")), ""), "connects to nothing by itself");
    cJSON_Delete(j);
}

int main(void)
{
    test_color();
    test_icon_names();
    test_builtin_icon_refs();
    test_key_state();
    test_knob_value();
    test_default_config();
    test_script_names();
    test_label_enums();
    test_bar_parse();
    test_validate();
    test_depth();
    test_saved_at();
    test_knob_overlay();
    test_page_buttons();
    printf("test_config: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
