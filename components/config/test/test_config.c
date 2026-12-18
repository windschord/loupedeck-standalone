/*
 * Host tests for the pure part of the configuration (config_validate.c) and the script-name rule
 * (script_store.c, compiled in unchanged). Table driven; run with -Wall -Wextra -Werror (+ASan/UBSan in CI).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"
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
        { "brightness null", "{\"brightness\":null,\"pages\":[{\"name\":\"A\"}]}", false, "brightness" },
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
          "{\"brightness\":6,\"active_page\":0,\"mqtt\":{\"uri\":\"\"},\"pages\":[{\"name\":\"Home\",\"keys\":[{\"index\":0,\"bg\":\"#0050A0\",\"label\":\"Page 2\","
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

int main(void)
{
    test_color();
    test_icon_names();
    test_script_names();
    test_label_enums();
    test_validate();
    test_depth();
    test_page_buttons();
    printf("test_config: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
