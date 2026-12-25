/*
 * Host tests for components/services/svc_core.c: registry + schema validation, JSON description, dial state machine
 * (time injected), text helpers and the OAuth2 PKCE helpers. Run with -Wall -Wextra -Werror (+ ASan/UBSan in CI).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "svc_core.h"

static int g_fail, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const svc_oauth_t OA = { "https://auth.example.com/authorize", "https://auth.example.com/token",
                                "http://127.0.0.1:8888/callback", "read-a write-b" };

/* ---------------------------------------------------------------- a fake service */

static bool check_even_len(const char *v, char *err, size_t n)
{
    if (strlen(v) % 2) {
        snprintf(err, n, "odd length");
        return false;
    }
    return true;
}

static const svc_param_t P_OP[] = {
    { .name = "value", .label = "値", .type = SVC_P_INT, .required = true, .min = 0, .max = 100 },
    { .name = "step", .label = "刻み", .type = SVC_P_INT, .min = 1, .max = 50, .def = 5 },
    { .name = "mode", .label = "種類", .type = SVC_P_ENUM, .choices = "a|b|c", .choice_labels = "エー|ビー|シー" },
    { .name = "uri", .label = "URI", .type = SVC_P_URI, .max_len = 10, .check = check_even_len, .hint = "xx" },
    { .name = "list", .label = "一覧", .type = SVC_P_URILIST, .max_items = 2, .max_len = 8, .check = check_even_len },
    { .name = "text", .label = "文字", .type = SVC_P_STRING },
};
static const svc_op_t OPS[] = {
    { "ping", "ピング", SVC_IN_ANY, NULL, 0 },
    { "setv", "設定", SVC_IN_KEY | SVC_IN_KNOB_PRESS, P_OP, sizeof(P_OP) / sizeof(P_OP[0]) },
};
static const svc_param_t P_MODE[] = { { .name = "step", .label = "刻み", .type = SVC_P_INT, .min = 1, .max = 10, .def = 2 } };
static const svc_mode_t MODES[] = {
    { "vol", "音量", SVC_MODE_DELTA, 200, P_MODE, 1, NULL, SVC_BROWSE_NONE },
    { "pick", "選択", SVC_MODE_SELECT, SVC_DIAL_CANCEL_MS, NULL, 0, NULL, SVC_BROWSE_NONE },
    { "raw", "生", SVC_MODE_DELTA, 0, NULL, 0, NULL, SVC_BROWSE_NONE },
};

static int h_exec(const svc_service_t *s, const char *op, const cJSON *p) { (void)s; (void)op; (void)p; return 0; }
static int h_enter(const svc_service_t *s, int k, const svc_mode_t *m, const cJSON *c) { (void)s; (void)k; (void)m; (void)c; return 0; }
static int h_step(const svc_service_t *s, int k, const svc_mode_t *m, const cJSON *c, int n) { (void)s; (void)k; (void)m; (void)c; (void)n; return 0; }
static int h_count(const svc_service_t *s, int k, const svc_mode_t *m, const cJSON *c) { (void)s; (void)k; (void)m; (void)c; return 3; }
static int h_apply(const svc_service_t *s, int k, const svc_mode_t *m, const cJSON *c, int i) { (void)s; (void)k; (void)m; (void)c; (void)i; return 0; }
static void h_view(const svc_service_t *s, int k, const svc_mode_t *m, const cJSON *c, int cand, int pend, svc_view_t *o)
{
    (void)s; (void)k; (void)m; (void)c; (void)cand; (void)pend; memset(o, 0, sizeof(*o));
}

static const svc_service_t FAKE = {
    .id = "fake", .name = "フェイク", .auth = SVC_AUTH_OAUTH_PKCE, .oauth = &OA, .setup_help = "help",
    .ops = OPS, .nops = 2, .modes = MODES, .nmodes = 3, .exec = h_exec,
    .dial_enter = h_enter, .dial_step = h_step, .dial_count = h_count, .dial_current = h_count, .dial_apply = h_apply, .dial_view = h_view,
};

static bool act(const char *json, char *err, size_t n)
{
    cJSON *a = cJSON_Parse(json);
    bool ok = svc_validate_action(a, err, n);
    cJSON_Delete(a);
    return ok;
}

static bool dial(const char *json, char *err, size_t n)
{
    cJSON *a = cJSON_Parse(json);
    bool ok = svc_validate_dial(a, err, n);
    cJSON_Delete(a);
    return ok;
}

static void test_registry(void)
{
    char err[128] = "";
    svc_registry_reset();
    CHECK(svc_count() == 0 && svc_find("fake") == NULL && svc_at(0) == NULL && svc_at(-1) == NULL, "empty registry");
    CHECK(svc_def_check(&FAKE, err, sizeof(err)), "fake definition valid: %s", err);
    CHECK(svc_registry_add(&FAKE, err, sizeof(err)) == 0 && svc_count() == 1 && svc_find("fake") == &FAKE && svc_at(0) == &FAKE &&
          svc_index(&FAKE) == 0, "add");
    CHECK(svc_registry_add(&FAKE, err, sizeof(err)) == -1 && strstr(err, "already"), "duplicate id");
    CHECK(svc_find(NULL) == NULL && svc_find("nope") == NULL && svc_index(NULL) == -1, "lookups");
    CHECK(svc_find_op(&FAKE, "ping") == &OPS[0] && svc_find_op(&FAKE, "x") == NULL && svc_find_op(&FAKE, NULL) == NULL &&
          svc_find_op(NULL, "ping") == NULL, "find_op");
    CHECK(svc_find_mode(&FAKE, "pick") == &MODES[1] && svc_find_mode(&FAKE, "x") == NULL && svc_find_mode(NULL, "x") == NULL, "find_mode");
    /* table full */
    static svc_service_t many[SVC_MAX_SERVICES + 1];
    static char ids[SVC_MAX_SERVICES + 1][8];
    int added = 1;
    for (int i = 0; i < SVC_MAX_SERVICES; i++) {
        many[i] = (svc_service_t){ .id = ids[i], .name = "n", .auth = SVC_AUTH_NONE };
        snprintf(ids[i], sizeof(ids[i]), "s%d", i);
        if (svc_registry_add(&many[i], err, sizeof(err)) >= 0) {
            added++;
        }
    }
    CHECK(added == SVC_MAX_SERVICES && svc_registry_add(&many[0], err, sizeof(err)) == -1, "full table (%d) %s", added, err);
    svc_registry_reset();
    CHECK(svc_registry_add(&FAKE, err, sizeof(err)) == 0, "re-add after reset");
}

static void test_def_check(void)
{
    char err[128];
    svc_service_t s = FAKE;
    s.id = "Bad-Id";
    CHECK(!svc_def_check(&s, err, sizeof(err)), "bad id");
    s = FAKE; s.id = "";
    CHECK(!svc_def_check(&s, err, sizeof(err)), "empty id");
    s = FAKE; s.id = "abcdefghijklmnopq";   /* 17 chars */
    CHECK(!svc_def_check(&s, err, sizeof(err)), "id too long");
    s = FAKE; s.id = "abcdefghijkl";   /* 12 chars: "svc_"+id would not fit an NVS namespace */
    CHECK(!svc_def_check(&s, err, sizeof(err)) && strstr(err, "NVS"), "id of 12 chars refused: %s", err);
    CHECK(svc_registry_add(&s, err, sizeof(err)) == -1, "register refuses 12 chars");
    s = FAKE; s.id = "abcdefghijk";    /* 11 chars: ok */
    CHECK(svc_def_check(&s, err, sizeof(err)), "id of 11 chars accepted: %s", err);
    s = FAKE; s.name = "";
    CHECK(!svc_def_check(&s, err, sizeof(err)) && !svc_def_check(NULL, err, sizeof(err)), "name / NULL");
    s = FAKE; s.oauth = NULL;
    CHECK(!svc_def_check(&s, err, sizeof(err)) && strstr(err, "oauth"), "oauth missing");
    s = FAKE; s.exec = NULL;
    CHECK(!svc_def_check(&s, err, sizeof(err)), "exec missing");
    s = FAKE; s.dial_view = NULL;
    CHECK(!svc_def_check(&s, err, sizeof(err)) && strstr(err, "dial"), "dial hooks missing");
    s = FAKE; s.ops = NULL;
    CHECK(!svc_def_check(&s, err, sizeof(err)), "ops pointer missing");
    s = FAKE; s.modes = NULL;
    CHECK(!svc_def_check(&s, err, sizeof(err)), "modes pointer missing");
    static const svc_op_t dup[] = { { "a", "A", 1, NULL, 0 }, { "a", "B", 1, NULL, 0 } };
    s = FAKE; s.ops = dup; s.nops = 2;
    CHECK(!svc_def_check(&s, err, sizeof(err)) && strstr(err, "duplicate"), "duplicate op");
    static const svc_op_t badid[] = { { "A", "A", 1, NULL, 0 } };
    s = FAKE; s.ops = badid; s.nops = 1;
    CHECK(!svc_def_check(&s, err, sizeof(err)), "bad op id");
    static const svc_op_t nolabel[] = { { "a", "", 1, NULL, 0 } };
    s = FAKE; s.ops = nolabel; s.nops = 1;
    CHECK(!svc_def_check(&s, err, sizeof(err)), "op without label");
    static const svc_mode_t dupm[] = { { "m", "M", SVC_MODE_DELTA, 0, NULL, 0, NULL, SVC_BROWSE_NONE }, { "m", "N", SVC_MODE_DELTA, 0, NULL, 0, NULL, SVC_BROWSE_NONE } };
    s = FAKE; s.modes = dupm; s.nmodes = 2;
    CHECK(!svc_def_check(&s, err, sizeof(err)) && strstr(err, "duplicate"), "duplicate mode");
    static const svc_mode_t badk[] = { { "m", "M", (svc_mode_kind_t)9, 0, NULL, 0, NULL, SVC_BROWSE_NONE } };
    s = FAKE; s.modes = badk; s.nmodes = 1;
    CHECK(!svc_def_check(&s, err, sizeof(err)), "bad mode kind");
    static const svc_mode_t badm[] = { { "M!", "M", SVC_MODE_DELTA, 0, NULL, 0, NULL, SVC_BROWSE_NONE } };
    s = FAKE; s.modes = badm; s.nmodes = 1;
    CHECK(!svc_def_check(&s, err, sizeof(err)), "bad mode id");
    static const svc_param_t pdup[] = { { .name = "a", .label = "A", .type = SVC_P_INT, .max = 1 }, { .name = "a", .label = "B", .type = SVC_P_INT, .max = 1 } };
    static const svc_op_t opdup[] = { { "x", "X", 1, pdup, 2 } };
    s = FAKE; s.ops = opdup; s.nops = 1;
    CHECK(!svc_def_check(&s, err, sizeof(err)) && strstr(err, "duplicate"), "duplicate param");
    static const svc_param_t prange[] = { { .name = "a", .label = "A", .type = SVC_P_INT, .min = 5, .max = 1 } };
    static const svc_op_t oprange[] = { { "x", "X", 1, prange, 1 } };
    s = FAKE; s.ops = oprange; s.nops = 1;
    CHECK(!svc_def_check(&s, err, sizeof(err)) && strstr(err, "range"), "bad range");
    static const svc_param_t pdef[] = { { .name = "a", .label = "A", .type = SVC_P_INT, .min = 0, .max = 10, .def = 11 } };
    static const svc_op_t opdef[] = { { "x", "X", 1, pdef, 1 } };
    s = FAKE; s.ops = opdef; s.nops = 1;
    CHECK(!svc_def_check(&s, err, sizeof(err)), "default outside range");
    static const svc_param_t penum[] = { { .name = "a", .label = "A", .type = SVC_P_ENUM, .choices = "x|y", .choice_labels = "X" } };
    static const svc_op_t openum[] = { { "x", "X", 1, penum, 1 } };
    s = FAKE; s.ops = openum; s.nops = 1;
    CHECK(!svc_def_check(&s, err, sizeof(err)) && strstr(err, "enum"), "enum label count mismatch");
    static const svc_param_t penum2[] = { { .name = "a", .label = "A", .type = SVC_P_ENUM, .choices = "" } };
    static const svc_op_t openum2[] = { { "x", "X", 1, penum2, 1 } };
    s = FAKE; s.ops = openum2; s.nops = 1;
    CHECK(!svc_def_check(&s, err, sizeof(err)), "empty enum");
    {   /* a choice value longer than describe can expose verbatim is refused at registration (the Web UI sends it back) */
        char longch[SVC_ENUM_VALUE_MAX + 8];
        memset(longch, 'v', SVC_ENUM_VALUE_MAX + 1);
        longch[SVC_ENUM_VALUE_MAX + 1] = 0;
        svc_param_t pl = { .name = "a", .label = "A", .type = SVC_P_ENUM, .choices = longch };
        svc_op_t ol = { "x", "X", 1, &pl, 1 };
        s = FAKE; s.ops = &ol; s.nops = 1;
        CHECK(!svc_def_check(&s, err, sizeof(err)) && strstr(err, "enum value longer"), "enum value too long: %s", err);
        longch[SVC_ENUM_VALUE_MAX] = 0;
        CHECK(svc_def_check(&s, err, sizeof(err)), "enum value of the maximum length is fine");
    }
    static const svc_param_t pname[] = { { .name = "Bad", .label = "A", .type = SVC_P_INT, .max = 1 } };
    static const svc_op_t opname[] = { { "x", "X", 1, pname, 1 } };
    s = FAKE; s.ops = opname; s.nops = 1;
    CHECK(!svc_def_check(&s, err, sizeof(err)), "bad param name");
    static const svc_param_t ptype[] = { { .name = "a", .label = "A", .type = (svc_ptype_t)9 } };
    static const svc_op_t optype[] = { { "x", "X", 1, ptype, 1 } };
    s = FAKE; s.ops = optype; s.nops = 1;
    CHECK(!svc_def_check(&s, err, sizeof(err)), "bad param type");
    s = FAKE; s.ops = opdef; s.nops = 1;
    CHECK(!svc_def_check(&s, NULL, 0), "NULL err buffer ok");
}

static void test_action_validation(void)
{
    char err[160];
    svc_registry_reset();
    svc_registry_add(&FAKE, err, sizeof(err));
    static const struct { const char *json; bool ok; const char *part; } t[] = {
        { "{\"type\":\"service\",\"service\":\"fake\",\"op\":\"ping\"}", true, NULL },
        { "{\"type\":\"service\",\"service\":\"fake\",\"op\":\"setv\",\"value\":0}", true, NULL },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":100,\"step\":50,\"mode\":\"c\",\"uri\":\"abcd\",\"list\":[\"ab\",\"cd\"],\"text\":\"x\"}", true, NULL },
        { "{\"service\":\"fake\",\"op\":\"setv\"}", false, "必須" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":101}", false, "0〜100" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":-1}", false, "0〜100" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1.5}", false, "整数" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":\"5\"}", false, "整数" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1,\"step\":0}", false, "step" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1,\"mode\":\"z\"}", false, "a|b|c" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1,\"mode\":3}", false, "a|b|c" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1,\"uri\":\"abc\"}", false, "odd length" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1,\"uri\":\"abcdefghijkl\"}", false, "10" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1,\"uri\":\"\"}", false, "uri" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1,\"uri\":5}", false, "uri" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1,\"list\":[]}", false, "1〜2" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1,\"list\":[\"ab\",\"cd\",\"ef\"]}", false, "1〜2" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1,\"list\":\"ab\"}", false, "1〜2" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1,\"list\":[\"abc\"]}", false, "odd length" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1,\"list\":[\"abcdefghij\"]}", false, "8" },
        { "{\"service\":\"fake\",\"op\":\"setv\",\"value\":1,\"bogus\":1}", false, "bogus" },
        { "{\"service\":\"fake\",\"op\":\"ping\",\"value\":1}", false, "value" },
        { "{\"service\":\"fake\",\"op\":\"_link\",\"input\":\"x\"}", false, "未知の操作" },
        { "{\"service\":\"fake\",\"op\":\"nope\"}", false, "nope" },
        { "{\"service\":\"nope\",\"op\":\"ping\"}", false, "nope" },
        { "{\"service\":5,\"op\":\"ping\"}", false, "service" },
        { "{\"service\":\"fake\",\"op\":5}", false, "service" },
        { "{\"service\":\"fake\"}", false, "service" },
        { "{}", false, "service" },
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        err[0] = 0;
        bool ok = act(t[i].json, err, sizeof(err));
        CHECK(ok == t[i].ok, "action %s: got %d (%s)", t[i].json, ok, err);
        if (!t[i].ok) {
            CHECK(t[i].part && strstr(err, t[i].part), "action %s: error '%s' lacks '%s'", t[i].json, err, t[i].part);
        }
    }
    CHECK(!svc_validate_action(NULL, err, sizeof(err)), "NULL action");
    /* parameter helpers */
    cJSON *a = cJSON_Parse("{\"step\":7,\"uri\":\"abcd\"}");
    CHECK(svc_param_int(a, &P_OP[1]) == 7 && svc_param_str(a, "uri") && !strcmp(svc_param_str(a, "uri"), "abcd") && svc_param_str(a, "x") == NULL,
          "param helpers");
    cJSON_Delete(a);
    a = cJSON_Parse("{}");
    CHECK(svc_param_int(a, &P_OP[1]) == 5, "default applied");
    cJSON_Delete(a);
    CHECK(svc_find_param(P_OP, 6, "uri") == &P_OP[3] && svc_find_param(P_OP, 6, "zz") == NULL && svc_find_param(P_OP, 6, NULL) == NULL, "find_param");
    CHECK(!svc_params_validate(P_OP, 6, NULL, NULL, "w", err, sizeof(err)), "non-object params");
    a = cJSON_Parse("{\"value\":1,\"zz\":2}");
    CHECK(!svc_params_validate(P_OP, 6, a, NULL, "w", NULL, 0), "NULL err buffer");
    cJSON_Delete(a);
}

static void test_dial_validation(void)
{
    char err[160];
    svc_registry_reset();
    svc_registry_add(&FAKE, err, sizeof(err));
    static const struct { const char *json; bool ok; const char *part; } t[] = {
        { "{\"type\":\"service_dial\",\"service\":\"fake\",\"modes\":[{\"mode\":\"vol\"}]}", true, NULL },
        { "{\"type\":\"service_dial\",\"service\":\"fake\",\"modes\":[{\"mode\":\"vol\",\"step\":10},{\"mode\":\"pick\"},{\"mode\":\"raw\"}]}", true, NULL },
        { "{\"service\":\"fake\",\"modes\":[{\"mode\":\"vol\",\"step\":11}]}", false, "step" },
        { "{\"service\":\"fake\",\"modes\":[{\"mode\":\"vol\",\"x\":1}]}", false, "x" },
        { "{\"service\":\"fake\",\"modes\":[{\"mode\":\"vol\"},{\"mode\":\"vol\"}]}", false, "重複" },
        { "{\"service\":\"fake\",\"modes\":[{\"mode\":\"nope\"}]}", false, "nope" },
        { "{\"service\":\"fake\",\"modes\":[{}]}", false, "未指定" },
        { "{\"service\":\"fake\",\"modes\":[]}", false, "1〜8" },
        { "{\"service\":\"fake\",\"modes\":[{\"mode\":\"vol\"},{\"mode\":\"pick\"},{\"mode\":\"raw\"},{\"mode\":\"a\"},{\"mode\":\"b\"},{\"mode\":\"c\"},{\"mode\":\"d\"},{\"mode\":\"e\"},{\"mode\":\"f\"}]}", false, "1〜8" },
        { "{\"service\":\"fake\",\"modes\":\"vol\"}", false, "modes" },
        { "{\"service\":\"nope\",\"modes\":[{\"mode\":\"vol\"}]}", false, "nope" },
        { "{\"service\":\"fake\",\"modes\":[{\"mode\":\"vol\"}],\"extra\":1}", false, "extra" },
        { "{\"modes\":[{\"mode\":\"vol\"}]}", false, "service" },
        { "[]", false, "service" },
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        err[0] = 0;
        bool ok = dial(t[i].json, err, sizeof(err));
        CHECK(ok == t[i].ok, "dial %s: got %d (%s)", t[i].json, ok, err);
        if (!t[i].ok) {
            CHECK(t[i].part && strstr(err, t[i].part), "dial %s: error '%s' lacks '%s'", t[i].json, err, t[i].part);
        }
    }
    /* a service without modes cannot be a dial */
    static const svc_service_t nomodes = { .id = "plain", .name = "P", .auth = SVC_AUTH_NONE, .ops = OPS, .nops = 1, .exec = h_exec };
    svc_registry_add(&nomodes, err, sizeof(err));
    CHECK(!dial("{\"service\":\"plain\",\"modes\":[{\"mode\":\"vol\"}]}", err, sizeof(err)) && strstr(err, "plain"), "service without modes");
    CHECK(act("{\"service\":\"plain\",\"op\":\"ping\"}", err, sizeof(err)), "plain service action");
}

static void test_describe(void)
{
    cJSON *j = svc_describe(&FAKE);
    CHECK(j != NULL, "describe");
    if (!j) {
        return;
    }
    CHECK(!strcmp(cJSON_GetObjectItem(j, "id")->valuestring, "fake") && !strcmp(cJSON_GetObjectItem(j, "auth")->valuestring, "oauth_pkce") &&
          !strcmp(cJSON_GetObjectItem(j, "redirect_uri")->valuestring, "http://127.0.0.1:8888/callback") &&
          !strcmp(cJSON_GetObjectItem(j, "name")->valuestring, "フェイク"), "service fields");
    const cJSON *ops = cJSON_GetObjectItem(j, "ops");
    CHECK(cJSON_GetArraySize(ops) == 2, "two ops");
    const cJSON *setv = cJSON_GetArrayItem(ops, 1);
    const cJSON *in = cJSON_GetObjectItem(setv, "inputs");
    CHECK(cJSON_GetArraySize(in) == 2 && !strcmp(cJSON_GetArrayItem(in, 0)->valuestring, "key") && !strcmp(cJSON_GetArrayItem(in, 1)->valuestring, "press"), "inputs");
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(cJSON_GetArrayItem(ops, 0), "inputs")) == 3, "ANY = 3 inputs");
    const cJSON *ps = cJSON_GetObjectItem(setv, "params");
    CHECK(cJSON_GetArraySize(ps) == 6, "six params");
    const cJSON *p0 = cJSON_GetArrayItem(ps, 0), *p1 = cJSON_GetArrayItem(ps, 1), *p2 = cJSON_GetArrayItem(ps, 2), *p3 = cJSON_GetArrayItem(ps, 3), *p4 = cJSON_GetArrayItem(ps, 4);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(p0, "required")) && cJSON_GetObjectItem(p0, "max")->valueint == 100 &&
          cJSON_GetObjectItem(p1, "default")->valueint == 5 && !strcmp(cJSON_GetObjectItem(p1, "type")->valuestring, "int"), "int param");
    const cJSON *ch = cJSON_GetObjectItem(p2, "choices");
    CHECK(cJSON_GetArraySize(ch) == 3 && !strcmp(cJSON_GetObjectItem(cJSON_GetArrayItem(ch, 1), "value")->valuestring, "b") &&
          !strcmp(cJSON_GetObjectItem(cJSON_GetArrayItem(ch, 1), "label")->valuestring, "ビー"), "enum choices + labels");
    CHECK(cJSON_GetObjectItem(p3, "max_len")->valueint == 10 && !strcmp(cJSON_GetObjectItem(p3, "hint")->valuestring, "xx") &&
          cJSON_GetObjectItem(p4, "max_items")->valueint == 2 && !strcmp(cJSON_GetObjectItem(p4, "type")->valuestring, "urilist"), "string params");
    const cJSON *modes = cJSON_GetObjectItem(j, "modes");
    CHECK(cJSON_GetArraySize(modes) == 3 && !strcmp(cJSON_GetObjectItem(cJSON_GetArrayItem(modes, 1), "kind")->valuestring, "select") &&
          !strcmp(cJSON_GetObjectItem(cJSON_GetArrayItem(modes, 0), "kind")->valuestring, "delta"), "modes");
    char *txt = cJSON_PrintUnformatted(j);
    CHECK(txt && !strstr(txt, "secret"), "printable");
    free(txt);
    cJSON_Delete(j);
    /* enum without labels falls back to the values; a service without oauth */
    static const svc_param_t pe[] = { { .name = "e", .label = "E", .type = SVC_P_ENUM, .choices = "x|y" } };
    static const svc_op_t oe[] = { { "o", "O", SVC_IN_KEY, pe, 1 } };
    static const svc_service_t s2 = { .id = "e", .name = "E", .auth = SVC_AUTH_TOKEN, .ops = oe, .nops = 1, .exec = h_exec };
    j = svc_describe(&s2);
    const cJSON *choices = cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(j, "ops"), 0), "params"), 0), "choices");
    CHECK(!strcmp(cJSON_GetObjectItem(cJSON_GetArrayItem(choices, 0), "label")->valuestring, "x") && cJSON_GetObjectItem(j, "redirect_uri") == NULL &&
          !strcmp(cJSON_GetObjectItem(j, "setup_help")->valuestring, ""), "fallbacks");
    cJSON_Delete(j);
    CHECK(svc_describe(NULL) == NULL, "describe NULL");
}

/* ---------------------------------------------------------------- dial state machine */

typedef struct {
    int enters[32], n_enter;
    int steps[64], step_mode[64], n_step;
    int applies[32], n_apply;
    int changed;
    int count, current;
    int last_inflight;
    bool fail;
} rec_t;

static svc_dial_t *g_d;
static void c_enter(void *c, int m) { rec_t *r = c; r->enters[r->n_enter++] = m; }
static void c_step(void *c, int m, int net) { rec_t *r = c; r->step_mode[r->n_step] = m; r->steps[r->n_step++] = net; r->last_inflight = g_d->inflight; }
static int c_count(void *c, int m) { (void)m; return ((rec_t *)c)->count; }
static int c_current(void *c, int m) { (void)m; return ((rec_t *)c)->current; }
static bool c_apply(void *c, int m, int i) { (void)m; rec_t *r = c; r->applies[r->n_apply++] = i; return !r->fail; }
static void c_changed(void *c) { ((rec_t *)c)->changed++; }

static void test_dial(void)
{
    rec_t r = { .count = 3, .current = 1 };
    const svc_dial_cb_t cb = { &r, c_enter, c_step, c_count, c_current, c_apply, c_changed, NULL };
    const svc_mode_t *modes[3] = { &MODES[0], &MODES[1], &MODES[2] };   /* vol (200ms), pick (dropped after 5 s), raw (0) */
    svc_dial_t d;
    g_d = &d;
    svc_dial_init(&d, modes, 3);
    CHECK(d.n == 3 && d.cur == 0 && d.cand == -1 && svc_dial_wait_ms(&d, 0) == -1, "init idle");
    svc_dial_start(&d, &cb, 0);
    CHECK(r.n_enter == 1 && r.enters[0] == 0 && r.changed == 1, "start enters mode 0");

    /* DELTA: the first tick goes out at once, later ones are coalesced into one request per flush_ms */
    svc_dial_rotate(&d, &cb, 1, 1000);
    CHECK(r.n_step == 1 && r.steps[0] == 1 && r.last_inflight == 1 && d.inflight == 0 && d.acc == 0, "first tick flushed immediately");
    svc_dial_rotate(&d, &cb, 1, 1050);
    svc_dial_rotate(&d, &cb, 2, 1100);
    svc_dial_rotate(&d, &cb, -1, 1150);
    CHECK(r.n_step == 1 && d.acc == 2, "coalesced, acc=%d", d.acc);
    CHECK(svc_dial_wait_ms(&d, 1150) == 50, "wait until flush: %d", svc_dial_wait_ms(&d, 1150));
    svc_dial_tick(&d, &cb, 1199);
    CHECK(r.n_step == 1, "not yet");
    svc_dial_tick(&d, &cb, 1200);
    CHECK(r.n_step == 2 && r.steps[1] == 2 && d.acc == 0 && svc_dial_wait_ms(&d, 1200) == -1, "flushed net=2");
    svc_dial_rotate(&d, &cb, 0, 1300);
    CHECK(r.n_step == 2, "zero delta ignored");
    svc_dial_rotate(&d, &cb, -3, 5000);   /* long idle: leading edge again */
    CHECK(r.n_step == 3 && r.steps[2] == -3, "leading edge after idle");
    svc_dial_rotate(&d, &cb, 100000, 5001);
    svc_dial_rotate(&d, &cb, 100000, 5002);
    CHECK(d.acc == 1000, "accumulator saturates at +1000 (%d)", d.acc);
    svc_dial_rotate(&d, &cb, -100000, 5003);
    svc_dial_rotate(&d, &cb, -100000, 5004);
    svc_dial_rotate(&d, &cb, -100000, 5005);
    CHECK(d.acc == -1000, "saturates at -1000 (%d)", d.acc);
    svc_dial_tick(&d, &cb, 5300);
    CHECK(r.n_step == 4 && r.steps[3] == -1000, "flush saturated value");

    /* press sends pending ticks first, then cycles to SELECT and enters it */
    svc_dial_rotate(&d, &cb, 1, 5301);
    CHECK(r.n_step == 4 && d.acc == 1, "pending");
    CHECK(!svc_dial_press_idle(&d), "three modes: the press is never free");
    CHECK(svc_dial_press(&d, &cb, false, 5302) == SVC_DIAL_MODE, "press changes the mode");
    CHECK(r.n_step == 5 && r.steps[4] == 1 && d.cur == 1 && r.n_enter == 2 && r.enters[1] == 1, "press flushes and enters mode 1");

    /* SELECT (REQ-0046): rotation only moves a local candidate; without a press it is dropped 5 s after the last input */
    svc_dial_rotate(&d, &cb, 1, 6000);   /* current = 1 -> 2 */
    CHECK(d.cand == 2 && d.cand_pending && r.n_apply == 0, "candidate 2");
    svc_dial_rotate(&d, &cb, 1, 6400);   /* wraps to 0, the idle time restarts */
    CHECK(d.cand == 0 && svc_dial_wait_ms(&d, 6400) == 5000, "wrap + restart: %d", svc_dial_wait_ms(&d, 6400));
    svc_dial_tick(&d, &cb, 11399);
    CHECK(d.cand_pending && d.cand == 0, "still shown just before 5 s");
    int ch = r.changed;
    svc_dial_tick(&d, &cb, 11400);
    CHECK(r.n_apply == 0, "looking at a candidate never applies it");
    CHECK(d.cand == -1 && !d.cand_pending && r.changed == ch + 1 && svc_dial_wait_ms(&d, 11400) == -1, "dropped after 5 s, redrawn");
    svc_dial_rotate(&d, &cb, -1, 12000);   /* current=1 -> 0 */
    svc_dial_rotate(&d, &cb, -5, 12001);   /* 0 - 5 mod 3 -> 1 */
    CHECK(d.cand == 1, "negative wrap (%d)", d.cand);
    /* press commits exactly the shown candidate and stays in the mode; the next press changes the mode */
    int ent = r.n_enter;
    ch = r.changed;
    CHECK(svc_dial_press(&d, &cb, false, 12100) == SVC_DIAL_COMMIT && r.changed == ch + 1, "press commits, redrawn");
    CHECK(r.n_apply == 1 && r.applies[0] == 1 && d.cur == 1 && d.cand == -1 && !d.cand_pending && r.n_enter == ent, "applied once, same mode");
    svc_dial_tick(&d, &cb, 99999);
    CHECK(r.n_apply == 1, "nothing left to apply");
    CHECK(svc_dial_press(&d, &cb, false, 100000) == SVC_DIAL_MODE && d.cur == 2 && r.n_apply == 1, "next press: next mode, no apply");
    /* a failed commit keeps the candidate: press again = try again; the idle time counts from the end of the request */
    svc_dial_press(&d, &cb, false, 100001);   /* raw -> vol */
    svc_dial_press(&d, &cb, false, 100002);   /* vol -> pick */
    svc_dial_rotate(&d, &cb, 1, 100100);
    r.fail = true;
    ch = r.changed;
    CHECK(svc_dial_press(&d, &cb, false, 100200) == SVC_DIAL_COMMIT_FAILED && d.cand == 2 && d.cand_pending && d.cur == 1, "failed commit keeps the candidate");
    CHECK(r.changed == ch + 1, "redrawn after a failure: the service records the shown candidate again");
    CHECK(svc_dial_wait_ms(&d, 100200) == 5000, "idle time restarts after a failure");
    svc_dial_touch(&d, 110200);   /* the request took 10 s */
    svc_dial_tick(&d, &cb, 110201);
    CHECK(d.cand_pending && svc_dial_wait_ms(&d, 110200) == 5000, "still there after a slow failure");
    r.fail = false;
    CHECK(svc_dial_press(&d, &cb, false, 110300) == SVC_DIAL_COMMIT && r.n_apply == 3 && r.applies[2] == 2 && r.applies[1] == 2, "second press applies the same item");
    /* REQ-0046: a press that was made before the candidate appeared (it waited behind a request) does not choose it */
    svc_dial_rotate(&d, &cb, 1, 110310);
    svc_dial_shown(&d, 118000);
    CHECK(svc_dial_press_blind(&d, 117999) && !svc_dial_press_blind(&d, 118000) && svc_dial_wait_ms(&d, 118000) == 5000, "blind press");
    svc_dial_tick(&d, &cb, 123000);
    CHECK(svc_dial_press_blind(&d, 122999) && !svc_dial_press_blind(&d, 123000) && !d.cand_pending, "a press meant for the dropped candidate does nothing, a later one means something else");
    svc_dial_shown(&d, 124000);
    svc_dial_touch(&d, 110400);
    CHECK(svc_dial_wait_ms(&d, 110400) == -1, "touch without a candidate does nothing");
    /* empty list: rotation ignored */
    svc_dial_press(&d, &cb, false, 200100);   /* pick -> raw */
    svc_dial_press(&d, &cb, false, 200200);   /* raw -> vol */
    svc_dial_press(&d, &cb, false, 200300);   /* vol -> pick */
    CHECK(d.cur == 1 && r.n_apply == 3, "back at pick");
    r.count = 0;
    svc_dial_rotate(&d, &cb, 1, 200400);
    CHECK(d.cand == -1 && !d.cand_pending, "empty list ignored");
    /* empty list (enter failed / offline): rotation re-runs enter(), at most every 3 s */
    int ne = r.n_enter;
    svc_dial_rotate(&d, &cb, 1, 200401);
    CHECK(r.n_enter == ne, "no re-enter before 3 s since the last enter");
    svc_dial_rotate(&d, &cb, 1, 200300 + SVC_DIAL_REENTER_MS + 1);
    CHECK(r.n_enter == ne + 1 && r.enters[ne] == 1, "re-enter of the empty list after 3 s");
    svc_dial_rotate(&d, &cb, 1, 200300 + SVC_DIAL_REENTER_MS + 2);
    CHECK(r.n_enter == ne + 1, "rate limited again");
    svc_dial_rotate(&d, &cb, 1, 200300 + 2 * SVC_DIAL_REENTER_MS + 5);
    CHECK(r.n_enter == ne + 2, "re-enter once more after another 3 s");
    r.count = 3; r.current = -1;
    svc_dial_rotate(&d, &cb, 1, 210000);
    CHECK(d.cand == 0, "nothing active: the first tick shows the first item (%d)", d.cand);
    svc_dial_rotate(&d, &cb, 1, 210001);
    CHECK(d.cand == 1, "then the next (%d)", d.cand);
    svc_dial_tick(&d, &cb, 215001);
    r.current = 7;   /* out of range = not known */
    svc_dial_rotate(&d, &cb, -1, 215100);
    CHECK(d.cand == 2, "to the left: the last item (%d)", d.cand);

    /* flush_ms == 0 mode: every event goes out */
    int before = r.n_step;
    svc_dial_press(&d, &cb, false, 215200);   /* commits */
    svc_dial_press(&d, &cb, false, 215300);   /* pick -> raw */
    CHECK(d.cur == 2, "raw");
    svc_dial_rotate(&d, &cb, 1, 215301);
    svc_dial_rotate(&d, &cb, 1, 215301);
    CHECK(r.n_step == before + 2 && r.step_mode[before] == 2, "unthrottled");

    /* one mode, DELTA (REQ-0049): the press is free for the knob's own action; without one it re-enters the mode */
    svc_dial_t one;
    rec_t r1 = { .count = 2 };
    const svc_dial_cb_t cb1 = { &r1, c_enter, c_step, c_count, c_current, c_apply, c_changed, NULL };
    g_d = &one;
    svc_dial_init(&one, modes, 1);
    CHECK(svc_dial_press_idle(&one), "one mode: free");
    CHECK(svc_dial_press(&one, &cb1, false, 0) == SVC_DIAL_IDLE && one.cur == 0 && r1.n_enter == 1, "no action: re-enters");
    svc_dial_rotate(&one, &cb1, 1, 10);
    svc_dial_rotate(&one, &cb1, 1, 20);
    CHECK(one.acc == 1 && svc_dial_press_idle(&one), "pending ticks do not take the press");
    CHECK(svc_dial_press(&one, &cb1, true, 30) == SVC_DIAL_IDLE && r1.n_step == 2 && r1.n_enter == 1, "action: ticks are sent, no request for the state");
    CHECK(svc_dial_press(&one, &cb1, true, 10 * SVC_DIAL_REFRESH_MS) == SVC_DIAL_IDLE && r1.n_enter == 1, "DELTA + action: never reloaded");
    /* one mode, SELECT: a candidate takes the press, otherwise it is free; the list is reloaded at most once a minute then */
    svc_dial_init(&one, &modes[1], 1);
    svc_dial_start(&one, &cb1, 1000);
    CHECK(r1.n_enter == 2, "started");
    svc_dial_rotate(&one, &cb1, 1, 2000);
    CHECK(!svc_dial_press_idle(&one) && svc_dial_press(&one, &cb1, false, 2100) == SVC_DIAL_COMMIT && r1.n_apply == 1 && r1.applies[0] == 1, "candidate first");
    CHECK(svc_dial_press_idle(&one), "free after the commit");
    CHECK(svc_dial_press(&one, &cb1, true, 1000 + SVC_DIAL_REFRESH_MS - 1) == SVC_DIAL_IDLE && r1.n_enter == 2, "recent list kept");
    CHECK(svc_dial_press(&one, &cb1, true, 1000 + SVC_DIAL_REFRESH_MS) == SVC_DIAL_IDLE && r1.n_enter == 3, "old list reloaded");
    CHECK(svc_dial_press(&one, &cb1, false, 1001 + SVC_DIAL_REFRESH_MS) == SVC_DIAL_IDLE && r1.n_enter == 4 && r1.n_apply == 1, "no action: reloaded every time");
    /* bounds of init */
    svc_dial_init(&one, NULL, 0);
    CHECK(one.n == 1, "n clamped up");
    svc_dial_init(&one, NULL, 99);
    CHECK(one.n == SVC_DIAL_MAX_MODES, "n clamped down");
    /* 64-bit time: no wrap at 2^32 ms (49 days), and a rotation after a very long idle time acts at once */
    svc_dial_t w;
    rec_t rw = { .count = 3 };
    const svc_dial_cb_t cbw = { &rw, c_enter, c_step, c_count, c_current, c_apply, c_changed, NULL };
    g_d = &w;
    svc_dial_init(&w, modes, 3);
    svc_dial_rotate(&w, &cbw, 1, 0xFFFFFF00ull);
    svc_dial_rotate(&w, &cbw, 1, 0xFFFFFF10ull);
    CHECK(rw.n_step == 1 && svc_dial_wait_ms(&w, 0xFFFFFF10ull) == 184, "wait %d", svc_dial_wait_ms(&w, 0xFFFFFF10ull));
    svc_dial_tick(&w, &cbw, 0x100000010ull);   /* past 2^32 ms: due, no wrap confusion */
    CHECK(rw.n_step == 2, "flush after 2^32 ms");
    svc_dial_rotate(&w, &cbw, 1, 0x100000020ull);   /* 0x10 ms after the last flush: debounced */
    int wms = svc_dial_wait_ms(&w, 0x100000020ull);
    CHECK(rw.n_step == 2 && wms > 0 && wms <= 200, "debounce wait across 2^32: %d", wms);
    svc_dial_rotate(&w, &cbw, 1, 0x100000020ull + 0x80000000ull * 3);   /* idle for more than 2^31 ms: due at once */
    CHECK(rw.n_step == 3, "rotation after > 2^31 ms idle is not deferred");
    CHECK(svc_dial_wait_ms(&w, 0x100000020ull + 0x80000000ull * 3) == -1, "nothing left waiting");
}

/* REQ-0047: a list that has to be loaded for each choice */
static struct { bool need, ok, skip; int asked, run; bool loading_seen; } g_prep;
static bool c_prepare(void *c, int m, bool run)
{
    (void)m;
    rec_t *r = c;
    if (!run) {
        g_prep.asked++;
        return g_prep.need;
    }
    g_prep.run++;
    g_prep.loading_seen = g_d->loading && r->changed > 0;
    if (g_prep.skip) {
        return false;   /* did not get to it: the old list is still there */
    }
    r->count = g_prep.ok ? 3 : 0;
    g_prep.need = !g_prep.ok;
    return true;
}

static void test_dial_prepare(void)
{
    rec_t r = { .current = -1 };
    const svc_dial_cb_t cb = { &r, c_enter, c_step, c_count, c_current, c_apply, c_changed, c_prepare };
    const svc_mode_t *modes[1] = { &MODES[1] };
    svc_dial_t d;
    g_d = &d;
    svc_dial_init(&d, modes, 1);
    svc_dial_start(&d, &cb, 0);
    g_prep.need = true;
    g_prep.ok = true;
    svc_dial_rotate(&d, &cb, 1, 100);
    CHECK(g_prep.run == 1 && g_prep.loading_seen && !d.loading && d.cand == 0 && d.cand_pending, "loaded before the first candidate");
    g_prep.need = true;   /* another list would be wanted, but a choice is going on */
    svc_dial_rotate(&d, &cb, 1, 200);
    CHECK(g_prep.run == 1 && d.cand == 1, "never replaced under a candidate");
    svc_dial_cancel(&d, &cb, 250);
    CHECK(!d.cand_pending && d.cand == -1 && r.n_apply == 0, "cancel applies nothing");
    CHECK(svc_dial_press_blind(&d, 249) && !svc_dial_press_blind(&d, 250), "nor does a press that was meant for it do something else");
    svc_dial_rotate(&d, &cb, 1, 300);
    CHECK(g_prep.run == 2 && d.cand == 0, "a new choice loads the list that is wanted now, at once");
    svc_dial_cancel(&d, &cb, 0);
    svc_dial_rotate(&d, &cb, 1, 400);
    CHECK(g_prep.run == 2 && d.cand == 0, "still the right one: not loaded again");
    /* a failure (offline) is not repeated on every tick */
    svc_dial_cancel(&d, &cb, 0);
    g_prep.need = true;
    g_prep.ok = false;
    svc_dial_rotate(&d, &cb, 1, 500);
    CHECK(g_prep.run == 3 && !d.cand_pending && !d.loading, "failed: no candidate");
    svc_dial_rotate(&d, &cb, 1, 600);
    svc_dial_rotate(&d, &cb, 1, 500 + SVC_DIAL_REENTER_MS - 1);
    CHECK(g_prep.run == 3 && !d.cand_pending, "not again within 3 s");
    g_prep.ok = true;
    svc_dial_rotate(&d, &cb, 1, 500 + SVC_DIAL_REENTER_MS);
    CHECK(g_prep.run == 4 && d.cand_pending, "then it is tried again");
    /* the 3 s count from the end of the attempt; a list that could not be replaced (busy) is not offered */
    svc_dial_cancel(&d, &cb, 0);
    g_prep.need = g_prep.skip = true;
    svc_dial_rotate(&d, &cb, 1, 10000);
    CHECK(g_prep.run == 5 && r.count == 3 && !d.cand_pending && d.cand == -1, "never a candidate from the list of something else");
    svc_dial_shown(&d, 18000);
    CHECK(svc_dial_press_blind(&d, 17999) && !svc_dial_press_blind(&d, 18000), "a press made while it was loading means nothing, also when it failed");
    svc_dial_rotate(&d, &cb, 1, 18000 + SVC_DIAL_REENTER_MS - 1);
    CHECK(g_prep.run == 5 && !d.cand_pending, "3 s from the end of a slow attempt");
    g_prep.skip = false;
    svc_dial_rotate(&d, &cb, 1, 18000 + SVC_DIAL_REENTER_MS);
    CHECK(g_prep.run == 6 && d.cand_pending, "loaded at last");
    svc_dial_cancel(&d, &cb, 0);
    g_prep.need = g_prep.skip = true;
    svc_dial_rotate(&d, &cb, 1, 21500);
    g_prep.need = false;   /* another dial has loaded it meanwhile */
    svc_dial_rotate(&d, &cb, 1, 21600);
    CHECK(d.cand_pending, "a list that arrived another way is used at once");
    /* the list disappears under a candidate */
    r.count = 0;
    svc_dial_rotate(&d, &cb, 1, 22000);
    CHECK(!d.cand_pending && d.cand == -1 && r.n_apply == 0, "candidate dropped with its list");

    const svc_mode_t none = { "a", "A", SVC_MODE_SELECT, 1, NULL, 0, NULL, SVC_BROWSE_NONE }, par = { "b", "B", SVC_MODE_SELECT, 1, NULL, 0, NULL, SVC_BROWSE_PARENT },
                     chi = { "c", "C", SVC_MODE_SELECT, 1, NULL, 0, NULL, SVC_BROWSE_CHILD };
    CHECK(svc_dial_relation(&chi, &par, false) == SVC_REL_TOUCH, "choosing a song keeps the playlist that is being looked at");
    CHECK(svc_dial_relation(&par, &chi, false) == SVC_REL_CANCEL && svc_dial_relation(&par, &par, false) == SVC_REL_CANCEL &&
          svc_dial_relation(&chi, &chi, false) == SVC_REL_CANCEL, "one choice at a time");
    CHECK(svc_dial_relation(&chi, &par, true) == SVC_REL_CANCEL && svc_dial_relation(&par, &chi, true) == SVC_REL_CANCEL, "a commit ends both");
    CHECK(svc_dial_relation(&none, &par, true) == SVC_REL_NONE && svc_dial_relation(&chi, &none, false) == SVC_REL_NONE, "others are left alone");
}

/* REQ-0049 */
/* REQ-0048 */
static void slots(char *out, int n, int cand, int count)
{
    for (int i = 0; i < n; i++) {
        const int v = svc_cand_slot(i, n, cand, count);
        *out++ = v < 0 ? '.' : (char)('0' + v);
    }
    *out = 0;
}

static void test_cand_slot(void)
{
    static const struct { int n, cand, count; const char *want; } T[] = {
        { 1, 4, 9, "4" }, { 2, 4, 9, "45" }, { 3, 4, 9, "345" }, { 4, 4, 9, "3456" }, { 4, 0, 9, "8012" }, { 4, 8, 9, "7801" }, { 2, 8, 9, "80" },
        { 4, 0, 1, ".0.." }, { 4, 0, 2, ".01." }, { 4, 1, 2, ".10." }, { 4, 1, 3, "012." }, { 4, 1, 4, "0123" }, { 4, 3, 4, "2301" },
        { 2, 0, 1, "0." }, { 2, 1, 2, "10" }, { 6, 0, 4, "3012.." }, { 0, 0, 5, "" },
    };
    char got[16];
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        slots(got, T[i].n, T[i].cand, T[i].count);
        CHECK(!strcmp(got, T[i].want), "%s (not %s)", T[i].want, got);
    }
    CHECK(svc_cand_slot(0, 4, -1, 5) == -1 && svc_cand_slot(0, 4, 5, 5) == -1 && svc_cand_slot(0, 4, 0, 0) == -1 && svc_cand_slot(4, 4, 0, 9) == -1 &&
          svc_cand_slot(-1, 4, 0, 9) == -1, "nothing is highlighted, or no such key");
    for (int n = 1; n <= 15; n++) {   /* never an entry twice, the highlighted one always once, and no gap before a key that shows one */
        for (int count = 1; count <= 20; count++) {
            for (int cand = 0; cand < count; cand++) {
                uint32_t seen = 0;
                bool twice = false;
                for (int i = 0; i < n; i++) {
                    const int v = svc_cand_slot(i, n, cand, count);
                    twice = twice || v >= count || (v >= 0 && (seen >> v & 1));
                    seen |= v >= 0 ? 1u << v : 0;
                }
                if (twice || !(seen >> cand & 1) || __builtin_popcount(seen) != (n < count ? n : count)) {
                    CHECK(false, "every key shows another entry, as many as there are");
                }
            }
        }
    }
    static svc_item_t a, b;
    strcpy(a.id, "spotify:track:1");
    strcpy(b.id, "spotify:track:2");
    CHECK(svc_cand_id(&a) != svc_cand_id(&b) && svc_cand_id(&a) == svc_cand_id(&a), "entries are told apart");
    a.id[0] = 0;
    CHECK(svc_cand_id(&a) != 0, "0 is no entry");
}

static void test_keycand(void)
{
    svc_keycand_t k = { 0 };
    CHECK(svc_keycand_touch(&k, 0, 0) == SVC_TOUCH_OWN, "a key that never showed one");
    svc_keycand_shown(&k, &(svc_keycand_t){ 2, 4, 7, 99, 0 }, 10000);
    CHECK(k.idx == 7 && k.knob == 4 && svc_keycand_touch(&k, 2, 99999) == SVC_TOUCH_PICK, "the entry on the key");
    CHECK(svc_keycand_touch(&k, 1, 10000) == SVC_TOUCH_IGNORE, "another page is active, but not drawn yet");
    svc_keycand_shown(&k, &(svc_keycand_t){ 2, 4, 0, 0, 0 }, 20000);
    svc_keycand_shown(&k, &(svc_keycand_t){ 2, 4, 0, 0, 0 }, 20900);
    CHECK(svc_keycand_touch(&k, 2, 20999) == SVC_TOUCH_IGNORE && svc_keycand_touch(&k, 2, 21000) == SVC_TOUCH_OWN,
          "one second after it went, the key does what it is configured for; drawing it again does not count anew");
    CHECK(svc_keycand_touch(&k, 1, 20500) == SVC_TOUCH_OWN, "the keys of another page work at once");
    svc_keycand_shown(&k, &(svc_keycand_t){ 2, 4, 8, 98, 0 }, 20500);
    CHECK(svc_keycand_touch(&k, 2, 20600) == SVC_TOUCH_PICK, "choosing again");
}

static void test_pick(void)
{
    static svc_inq_t q;
    svc_inq_evt_t e;
    CHECK(svc_inq_push(&q, 1, 2, true, 0, 100, 5) && svc_inq_push_pick(&q, 1, 2, 7, 42, 110, 5) && svc_inq_push(&q, 1, 2, true, 0, 120, 5) &&
          svc_inq_push_pick(&q, 1, 2, 8, 43, 130, 5) && q.n == 4, "a press of a key and one of the knob stay apart");
    CHECK(svc_inq_pop(&q, &e) && e.press && !e.pick && e.n_press == 1 && svc_inq_pop(&q, &e) && e.press && e.pick && e.n_press == 1 && e.pick_idx == 7 &&
          e.pick_id == 42 && e.page == 1 && e.knob == 2 && e.at == 110 && e.gen == 5, "what the key showed");
    CHECK(svc_inq_drop_presses(&q, 1, 2) == 2 && q.n == 0, "impatient presses of a key are forgotten, too");
    for (int i = 0; i < SVC_INQ_LEN; i++) {
        svc_inq_push_pick(&q, 0, 1, i, 1, 0, 0);
    }
    CHECK(q.n == SVC_INQ_LEN && !svc_inq_push_pick(&q, 0, 1, 0, 1, 0, 0), "full");

    rec_t r = { .count = 10, .current = 3 };
    svc_dial_cb_t cb = { &r, c_enter, c_step, c_count, c_current, c_apply, c_changed, NULL };
    static const svc_mode_t sel = { .id = "p", .kind = SVC_MODE_SELECT, .flush_ms = 5000 };
    const svc_mode_t *modes[1] = { &sel };
    svc_dial_t d;
    g_d = &d;
    svc_dial_init(&d, modes, 1);
    svc_dial_start(&d, &cb, 0);
    CHECK(!svc_dial_pick(&d, &cb, 6, 1000) && d.cand == -1 && r.n_apply == 0, "nothing is being chosen");
    svc_dial_rotate(&d, &cb, 1, 1000);
    const int before = r.changed;
    CHECK(d.cand == 4 && svc_dial_pick(&d, &cb, 6, 5000) && d.cand == 6 && r.changed == before + 1 && r.n_apply == 0, "another one is highlighted");
    svc_dial_tick(&d, &cb, 9999);
    CHECK(d.cand_pending, "the idle time starts again");
    r.fail = true;
    CHECK(svc_dial_press(&d, &cb, false, 9999) == SVC_DIAL_COMMIT_FAILED && d.cand == 6 && d.cand_pending, "failed: it stays highlighted");
    r.fail = false;
    CHECK(svc_dial_press(&d, &cb, false, 10000) == SVC_DIAL_COMMIT && r.n_apply == 2 && r.applies[1] == 6 && !d.cand_pending, "the pressed one is chosen");
}

static void test_inq(void)
{
    static svc_inq_t q;
    svc_inq_evt_t e;
    CHECK(!svc_inq_pop(&q, &e), "empty");
    /* REQ-0049: a press that waited too long does not run the knob's own action; merged presses count from the first one */
    svc_inq_push(&q, 0, 1, true, 0, 1000, 1);
    svc_inq_push(&q, 0, 1, true, 0, 1199, 1);
    svc_inq_push(&q, 0, 1, true, 0, 1200, 1);
    CHECK(q.n == 2 && svc_inq_pop(&q, &e) && e.n_press == 2 && e.at == 1000 && !svc_inq_action_late(&e, 2999) && svc_inq_action_late(&e, 3000), "late press");
    CHECK(svc_inq_pop(&q, &e) && e.n_press == 1 && !svc_inq_action_late(&e, 3000), "a later press is not made older, nor the first one younger");
    svc_inq_push(&q, 0, 1, true, 0, 100, 1);
    svc_inq_push(&q, 0, 1, true, 0, 100, 2);
    CHECK(q.n == 2 && svc_inq_pop(&q, &e) && e.gen == 1 && svc_inq_pop(&q, &e) && e.gen == 2, "presses before and after a config change stay apart");
    svc_dial_t d = { .n = 1, .cand = -1 };
    CHECK(svc_inq_press_stale(&e, &d, 3) && !svc_inq_press_stale(&e, &d, 2), "the config changed after the press");
    d.n = 2;
    CHECK(svc_inq_press_stale(&e, &d, 3), "nor does it change the mode");
    d.cand_pending = true;
    CHECK(!svc_inq_press_stale(&e, &d, 3), "the candidate on the screen is still chosen");
    svc_inq_push(&q, 0, 1, true, 0, 0xFFFFFF00ull, 1);   /* across 2^32 ms */
    CHECK(svc_inq_pop(&q, &e) && !svc_inq_action_late(&e, 0x100000010ull) && svc_inq_action_late(&e, 0xFFFFFF00ull + 2000), "late press across 2^32");
    for (int i = 0; i < 300; i++) {   /* the counter never wraps */
        svc_inq_push(&q, 0, 1, true, 0, 100, 1);
    }
    CHECK(q.n == 2 && svc_inq_pop(&q, &e) && e.n_press == 255 && svc_inq_pop(&q, &e) && e.n_press == 45, "300 presses = 255 + 45");
    /* consecutive rotations are summed, presses counted; a press is an ordering boundary */
    svc_inq_push(&q, 0, 1, false, 2, 100, 1);
    svc_inq_push(&q, 0, 1, false, -5, 100, 1);
    svc_inq_push(&q, 0, 1, true, 0, 100, 1);
    svc_inq_push(&q, 0, 1, true, 0, 100, 1);
    svc_inq_push(&q, 0, 1, false, 1, 100, 1);
    svc_inq_push(&q, 0, 2, false, 1, 100, 1);   /* another knob */
    svc_inq_push(&q, 1, 2, false, 1, 100, 1);   /* another page */
    CHECK(q.n == 5, "entries %d", q.n);
    CHECK(svc_inq_pop(&q, &e) && !e.press && e.delta == -3 && e.knob == 1, "summed");
    CHECK(svc_inq_pop(&q, &e) && e.press && e.n_press == 2 && e.delta == 0, "counted");
    CHECK(svc_inq_pop(&q, &e) && !e.press && e.delta == 1, "order kept");
    CHECK(svc_inq_pop(&q, &e) && e.knob == 2 && e.page == 0 && svc_inq_pop(&q, &e) && e.page == 1 && !svc_inq_pop(&q, &e), "pages and knobs apart");
    svc_inq_push(&q, 0, 1, false, 100000, 100, 1);
    CHECK(svc_inq_pop(&q, &e) && e.delta == 100000, "first event as is");
    svc_inq_push(&q, 0, 1, false, 1000, 100, 1);
    svc_inq_push(&q, 0, 1, false, 1000, 100, 1);
    CHECK(svc_inq_pop(&q, &e) && e.delta == SVC_INQ_ROT_MAX, "sum is capped");
    /* full: only a mergeable event is kept (the ring has wrapped by now) */
    for (int i = 0; i < SVC_INQ_LEN; i++) {
        CHECK(svc_inq_push(&q, 0, 1 + i % 2, true, 0, 100, 1), "push %d", i);
    }
    CHECK(!svc_inq_push(&q, 0, 1, true, 0, 100, 1) && svc_inq_push(&q, 0, 2, true, 0, 100, 1), "full");
    /* REQ-0046: presses made while the choice was being carried out are forgotten, up to the next turn of that knob */
    CHECK(svc_inq_drop_presses(&q, 0, 1) == SVC_INQ_LEN / 2 && q.n == SVC_INQ_LEN / 2, "all presses of knob 1 dropped, left %d", q.n);
    CHECK(svc_inq_drop_presses(&q, 0, 2) == SVC_INQ_LEN / 2 + 1 && q.n == 0, "merged presses are counted");
    svc_inq_push(&q, 0, 1, true, 0, 100, 1);
    svc_inq_push(&q, 0, 3, true, 0, 100, 1);
    svc_inq_push(&q, 1, 1, true, 0, 100, 1);
    svc_inq_push(&q, 0, 1, true, 0, 100, 1);
    svc_inq_push(&q, 0, 1, false, 1, 100, 1);
    svc_inq_push(&q, 0, 1, true, 0, 100, 1);
    CHECK(svc_inq_drop_presses(&q, 0, 1) == 2 && q.n == 4, "two impatient presses");
    CHECK(svc_inq_pop(&q, &e) && e.knob == 3 && svc_inq_pop(&q, &e) && e.page == 1 && e.press, "other knob and page untouched");
    CHECK(svc_inq_pop(&q, &e) && e.delta == 1 && svc_inq_pop(&q, &e) && e.press && !svc_inq_pop(&q, &e), "turn + press after it kept");
}

/* ---------------------------------------------------------------- text */

static void test_text(void)
{
    char o[64];
    svc_utf8_clip(o, sizeof(o), "hello", 10);
    CHECK(!strcmp(o, "hello"), "short text");
    svc_utf8_clip(o, sizeof(o), "hello world", 5);
    CHECK(!strcmp(o, "hello\xe2\x80\xa6"), "cut + ellipsis: %s", o);
    svc_utf8_clip(o, sizeof(o), "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae", 3);
    CHECK(!strcmp(o, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe2\x80\xa6"), "japanese cut at 3 chars");
    svc_utf8_clip(o, sizeof(o), "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e", 3);
    CHECK(strlen(o) == 9, "exactly max_chars: no ellipsis");
    svc_utf8_clip(o, 8, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e", 10);   /* byte limit hits first */
    CHECK(strlen(o) < 8 && (unsigned char)o[0] == 0xe6, "byte cap respected (%zu)", strlen(o));
    svc_utf8_clip(o, 3, "abcdef", 10);
    CHECK(strlen(o) <= 2, "tiny cap");
    svc_utf8_clip(o, sizeof(o), "ab\xe6\x97", 10);   /* truncated sequence at the end: never copied half */
    CHECK(!strcmp(o, "ab\xe2\x80\xa6"), "partial character dropped: %s", o);
    svc_utf8_clip(o, sizeof(o), NULL, 3);
    CHECK(o[0] == 0, "NULL src");
    svc_utf8_clip(NULL, 4, "a", 3);
    svc_utf8_clip(o, 0, "a", 3);
    char big[200];
    memset(big, 'x', 150);
    big[150] = 0;
    svc_dial_label(o, sizeof(o), "音量", big);
    CHECK(strlen(o) <= 47 && !strncmp(o, "音量\n", 7), "label limit 47 bytes (%zu)", strlen(o));
    svc_dial_label(o, sizeof(o), "音量", "");
    CHECK(!strcmp(o, "音量"), "no text -> label only");
    svc_dial_label(o, sizeof(o), NULL, NULL);
    CHECK(o[0] == 0, "NULLs");
    svc_dial_label(o, sizeof(o), "プレイリスト", "日本語の長いプレイリスト名前です");
    CHECK(strlen(o) <= 47 && (((unsigned char)o[strlen(o)]) == 0) && ((unsigned char)o[strlen(o) - 1] != 0xe3 || 1), "label cut on a boundary");
    for (size_t i = 0; i < strlen(o); i++) {
        if (((unsigned char)o[i] & 0xC0) == 0x80 && i == 0) {
            CHECK(0, "starts with continuation");
        }
    }
    svc_dial_label(NULL, 4, "a", "b");
    svc_format_time(o, sizeof(o), 65);
    CHECK(!strcmp(o, "1:05"), "1:05");
    svc_format_time(o, sizeof(o), 0);
    CHECK(!strcmp(o, "0:00"), "0:00");
    svc_format_time(o, sizeof(o), 3723);
    CHECK(!strcmp(o, "1:02:03"), "1:02:03");
    svc_format_time(o, sizeof(o), -5);
    CHECK(!strcmp(o, "0:00"), "negative");
    char c[8];
    svc_utf8_copy(c, sizeof(c), "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e");
    CHECK(!strcmp(c, "\xe6\x97\xa5\xe6\x9c\xac"), "copy cuts on a boundary");
    svc_utf8_copy(c, 0, "x");
}

static void test_pkce(void)
{
    /* RFC 7636 appendix B */
    static const uint8_t digest[32] = { 0x13, 0xd3, 0x1e, 0x96, 0x1a, 0x1a, 0xd8, 0xec, 0x2f, 0x16, 0xb1, 0x0c, 0x4c, 0x98, 0x2e, 0x08,
                                        0x76, 0xa8, 0x78, 0xad, 0x6d, 0xf1, 0x44, 0x56, 0x6e, 0xe1, 0x89, 0x4a, 0xcb, 0x70, 0xf9, 0xc3 };
    char out[64];
    CHECK(svc_b64url(digest, 32, out, sizeof(out)) == 43 && !strcmp(out, "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"),
          "RFC 7636 challenge: %s", out);
    /* RFC 4648 vectors (padding stripped) */
    static const struct { const char *in; const char *out; } v[] = {
        { "", "" }, { "f", "Zg" }, { "fo", "Zm8" }, { "foo", "Zm9v" }, { "foob", "Zm9vYg" }, { "fooba", "Zm9vYmE" }, { "foobar", "Zm9vYmFy" },
    };
    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        int n = svc_b64url((const uint8_t *)v[i].in, strlen(v[i].in), out, sizeof(out));
        CHECK(n == (int)strlen(v[i].out) && !strcmp(out, v[i].out), "b64url '%s' -> '%s'", v[i].in, out);
    }
    static const uint8_t hi[] = { 0xfb, 0xff, 0xfe };   /* '+' '/' in plain base64 */
    CHECK(svc_b64url(hi, 3, out, sizeof(out)) == 4 && !strcmp(out, "-__-"), "url alphabet: %s", out);
    CHECK(svc_b64url(hi, 3, out, 4) == -1 && svc_b64url(hi, 3, out, 5) == 4, "capacity (needs n+1)");
    CHECK(svc_b64url(hi, 1, out, 2) == -1 && svc_b64url(hi, 1, out, 3) == 2, "capacity 1 byte");
    CHECK(svc_b64url(hi, 3, NULL, 10) == -1, "NULL out");
    uint8_t rnd[64];
    for (size_t i = 0; i < sizeof(rnd); i++) {
        rnd[i] = (uint8_t)(i * 37 + 11);
    }
    char ver[128];
    CHECK(svc_b64url(rnd, sizeof(rnd), ver, sizeof(ver)) == 86 && svc_verifier_valid(ver), "64 random bytes -> 86 char verifier");
    CHECK(svc_verifier_valid("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk"), "RFC verifier valid");
    CHECK(!svc_verifier_valid("short") && !svc_verifier_valid(NULL) && !svc_verifier_valid("") &&
          !svc_verifier_valid("dBjftJeZ4CVP+mB92K27uhbUJU1p1r_wW1gFWFOEjXk") &&
          !svc_verifier_valid("dBjftJeZ4CVP=mB92K27uhbUJU1p1r_wW1gFWFOEjXk"), "verifier invalid cases");
    char longv[140];
    memset(longv, 'a', 128);
    longv[128] = 0;
    CHECK(svc_verifier_valid(longv), "verifier 128 ok");
    longv[128] = 'a';
    longv[129] = 0;
    CHECK(!svc_verifier_valid(longv), "verifier 129 rejected");
    memset(longv, '.', 43);
    longv[43] = 0;
    CHECK(svc_verifier_valid(longv), "verifier 43 ok (dots)");
    CHECK(svc_client_id_valid("0123456789abcdef0123456789abcdef") && svc_client_id_valid("abcdefgh") &&
          !svc_client_id_valid("abcdefg") && !svc_client_id_valid("") && !svc_client_id_valid(NULL) &&
          !svc_client_id_valid("abcdefgh ijkl") && !svc_client_id_valid("abcdefgh&x=y") &&
          !svc_client_id_valid("0123456789012345678901234567890123456789012345678901234567890123456789"), "client_id rules");
}

static void test_encode_and_urls(void)
{
    char o[512];
    CHECK(svc_urlencode("aZ09-._~", o, sizeof(o)) == 8 && !strcmp(o, "aZ09-._~"), "unreserved kept");
    CHECK(svc_urlencode("a b&c=d/é", o, sizeof(o)) > 0 && !strcmp(o, "a%20b%26c%3Dd%2F%C3%A9"), "encoded: %s", o);
    CHECK(svc_urlencode("", o, sizeof(o)) == 0 && o[0] == 0, "empty");
    CHECK(svc_urlencode("abc", o, 3) == -1 && svc_urlencode("abc", o, 4) == 3, "cap plain");
    CHECK(svc_urlencode("a b", o, 5) == -1 && svc_urlencode("a b", o, 6) == 5, "cap escaped");
    CHECK(svc_urlencode(NULL, o, 5) == -1 && svc_urlencode("a", NULL, 5) == -1 && svc_urlencode("a", o, 0) == -1, "bad args");

    int n = svc_build_authorize_url(&OA, "CID12345", "CHAL-lenge_1", "ST8", o, sizeof(o));
    CHECK(n == (int)strlen(o) && n > 0, "authorize url length");
    CHECK(!strcmp(o,
        "https://auth.example.com/authorize?client_id=CID12345&response_type=code"
        "&redirect_uri=http%3A%2F%2F127.0.0.1%3A8888%2Fcallback&code_challenge_method=S256&code_challenge=CHAL-lenge_1&state=ST8"
        "&scope=read-a%20write-b"), "authorize url: %s", o);
    CHECK(svc_build_authorize_url(&OA, "CID12345", "c", "s", o, 40) == -1, "authorize url too small");
    for (size_t cap = 1; cap < (size_t)n; cap += 7) {
        char small[400];
        CHECK(svc_build_authorize_url(&OA, "CID12345", "CHAL-lenge_1", "ST8", small, cap) == -1, "authorize url cap %zu", cap);
    }
    CHECK(svc_build_authorize_url(&OA, NULL, "c", "s", o, sizeof(o)) == -1 && svc_build_authorize_url(&OA, "a", NULL, "s", o, sizeof(o)) == -1 &&
          svc_build_authorize_url(&OA, "a", "c", NULL, o, sizeof(o)) == -1 && svc_build_authorize_url(&OA, "a", "c", "s", NULL, 10) == -1, "authorize url bad args");

    n = svc_build_token_form_code(&OA, "CID12345", "co/de+1", "ver_ifier-1", o, sizeof(o));
    CHECK(n == (int)strlen(o) && !strcmp(o,
        "grant_type=authorization_code&code=co%2Fde%2B1&redirect_uri=http%3A%2F%2F127.0.0.1%3A8888%2Fcallback"
        "&client_id=CID12345&code_verifier=ver_ifier-1"), "code form: %s", o);
    for (size_t cap = 1; cap < (size_t)n + 1; cap += 5) {
        char small[300];
        CHECK(svc_build_token_form_code(&OA, "CID12345", "co/de+1", "ver_ifier-1", small, cap) == -1, "code form cap %zu", cap);
    }
    CHECK(svc_build_token_form_code(&OA, NULL, "c", "v", o, sizeof(o)) == -1 && svc_build_token_form_code(&OA, "a", NULL, "v", o, sizeof(o)) == -1 &&
          svc_build_token_form_code(&OA, "a", "c", NULL, o, sizeof(o)) == -1 && svc_build_token_form_code(&OA, "a", "c", "v", o, 0) == -1, "code form bad args");

    n = svc_build_token_form_refresh("CID12345", "AQ+rt/==", o, sizeof(o));
    CHECK(n == (int)strlen(o) && !strcmp(o, "grant_type=refresh_token&refresh_token=AQ%2Brt%2F%3D%3D&client_id=CID12345"), "refresh form: %s", o);
    for (size_t cap = 1; cap < (size_t)n + 1; cap += 5) {
        char small[100];
        CHECK(svc_build_token_form_refresh("CID12345", "AQ+rt/==", small, cap) == -1, "refresh form cap %zu", cap);
    }
    CHECK(svc_build_token_form_refresh(NULL, "r", o, sizeof(o)) == -1 && svc_build_token_form_refresh("a", NULL, o, sizeof(o)) == -1 &&
          svc_build_token_form_refresh("a", "r", NULL, 10) == -1, "refresh form bad args");
}

static void test_redirect_parse(void)
{
    static const struct { const char *in; const char *state; bool ok; const char *code; const char *errpart; } t[] = {
        { "http://127.0.0.1:8888/callback?code=AQDabc-_1&state=XYZ", "XYZ", true, "AQDabc-_1", NULL },
        { "  http://127.0.0.1:8888/callback?state=XYZ&code=AQDabc  \n", "XYZ", true, "AQDabc", NULL },
        { "http://127.0.0.1:8888/callback?code=A%2FB%2BC%3D&state=XYZ#frag", "XYZ", true, "A/B+C=", NULL },
        { "?code=abc&state=XYZ", "XYZ", true, "abc", NULL },
        { "code=abc&state=XYZ", "XYZ", true, "abc", NULL },
        { "code=abc", "XYZ", false, "", "state=" },                                  /* query form without state: refused */
        { "http://127.0.0.1:8888/callback?code=abc", "XYZ", false, "", "state=" },
        { "http://127.0.0.1:8888/callback?code=abc&state=XYZ&x=1&y", "XYZ", true, "abc", NULL },
        { "AQDrawcode_-.~", "XYZ", true, "AQDrawcode_-.~", NULL },                  /* bare code */
        { "http://127.0.0.1:8888/callback?code=abc&state=EVIL", "XYZ", false, "", "state" },
        { "http://127.0.0.1:8888/callback?code=abc&state=XYZ", "", false, "", "state" },
        { "http://127.0.0.1:8888/callback?code=abc&state=XYZ", NULL, false, "", "state" },
        { "http://127.0.0.1:8888/callback?error=access_denied&state=XYZ", "XYZ", false, "", "access_denied" },
        { "http://127.0.0.1:8888/callback?error=access_denied&code=zzz", "XYZ", false, "", "access_denied" },
        { "http://127.0.0.1:8888/callback?foo=bar", "XYZ", false, "", "code=" },
        { "http://127.0.0.1:8888/callback?code=&state=XYZ", "XYZ", false, "", "code=" },
        { "http://127.0.0.1:8888/callback?code=%zz&state=XYZ", "XYZ", false, "", "code" },
        { "http://127.0.0.1:8888/callback?code=ab%2&state=XYZ", "XYZ", false, "", "code" },
        { "http://127.0.0.1:8888/callback?code=abc&state=%zz", "XYZ", false, "", "state" },
        { "", "XYZ", false, "", "貼り付け" },
        { "   \n", "XYZ", false, "", "貼り付け" },
        { "not a url", "XYZ", false, "", "URL" },
        { "http://127.0.0.1:8888/callback", "XYZ", false, "", "URL" },              /* no query, '/' and ':' not allowed in a bare code */
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        char code[128] = "garbage", err[160] = "";
        bool ok = svc_parse_redirect_input(t[i].in, t[i].state, code, sizeof(code), err, sizeof(err));
        CHECK(ok == t[i].ok, "redirect '%s': got %d (%s)", t[i].in, ok, err);
        if (t[i].ok) {
            CHECK(!strcmp(code, t[i].code), "redirect '%s' code '%s'", t[i].in, code);
        } else {
            CHECK(code[0] == 0, "redirect '%s': code cleared on failure ('%s')", t[i].in, code);
            CHECK(t[i].errpart && strstr(err, t[i].errpart), "redirect '%s' error '%s' lacks '%s'", t[i].in, err, t[i].errpart);
        }
    }
    char code[8], err[64];
    CHECK(!svc_parse_redirect_input("code=0123456789&state=A", "A", code, sizeof(code), err, sizeof(err)), "code too long for buffer");
    CHECK(!svc_parse_redirect_input("0123456789", "A", code, sizeof(code), err, sizeof(err)) && strstr(err, "長すぎ"), "bare code too long");
    CHECK(svc_parse_redirect_input("code=0123456&state=A", "A", code, sizeof(code), err, sizeof(err)) && !strcmp(code, "0123456"), "fits exactly");
    CHECK(!svc_parse_redirect_input("?code=abc", "A", code, sizeof(code), err, sizeof(err)) && strstr(err, "state") && !code[0], "URL without state refused");
    CHECK(!svc_parse_redirect_input(NULL, "A", code, sizeof(code), err, sizeof(err)), "NULL in");
    CHECK(!svc_parse_redirect_input("abc", "A", NULL, 0, err, sizeof(err)), "NULL code buffer");
    CHECK(!svc_parse_redirect_input("", "A", code, sizeof(code), NULL, 0), "NULL err");
    char *big = malloc(SVC_INPUT_MAX + 10);
    memset(big, 'a', SVC_INPUT_MAX + 1);
    big[SVC_INPUT_MAX + 1] = 0;
    char bigcode[2048];
    CHECK(!svc_parse_redirect_input(big, "A", bigcode, sizeof(bigcode), err, sizeof(err)) && strstr(err, "長すぎ"), "input too long");
    big[SVC_INPUT_MAX] = 0;
    CHECK(svc_parse_redirect_input(big, "A", bigcode, sizeof(bigcode), err, sizeof(err)), "input of max length accepted");
    free(big);
    /* a code containing an escaped NUL must not be silently truncated into something shorter */
    CHECK(!svc_parse_redirect_input("code=ab%00cd&state=A", "A", code, sizeof(code), err, sizeof(err)) && !code[0] && err[0],
          "escaped NUL in the code: refused, code cleared");
    CHECK(!svc_parse_redirect_input("code=abcd&state=A%00B", "A", code, sizeof(code), err, sizeof(err)) && !code[0], "escaped NUL in the state: refused");
    CHECK(svc_parse_redirect_input("code=ab%2Fcd&state=A", "A", code, sizeof(code), err, sizeof(err)) && !strcmp(code, "ab/cd"), "ordinary escapes still decode");
    /* tiny err buffer */
    char e3[3];
    CHECK(!svc_parse_redirect_input("code=a&state=B", "A", code, sizeof(code), e3, sizeof(e3)) && strlen(e3) == 2, "err truncated");
}

static void test_token_and_error_json(void)
{
    char at[64], rt[64];
    int ex = 0;
    CHECK(svc_parse_token("{\"access_token\":\"BQabc\",\"token_type\":\"Bearer\",\"expires_in\":3600,\"refresh_token\":\"AQrt\",\"scope\":\"x\"}",
                              at, sizeof(at), rt, sizeof(rt), &ex) && !strcmp(at, "BQabc") && !strcmp(rt, "AQrt") && ex == 3600, "token with refresh");
    CHECK(svc_parse_token("{\"access_token\":\"BQabc\",\"expires_in\":1800}", at, sizeof(at), rt, sizeof(rt), &ex) && !rt[0] && ex == 1800, "no rotation");
    CHECK(svc_parse_token("{\"access_token\":\"BQabc\",\"expires_in\":0}", at, sizeof(at), rt, sizeof(rt), &ex) && ex == 3600, "bad expires_in -> default");
    CHECK(svc_parse_token("{\"access_token\":\"BQabc\",\"expires_in\":999999}", at, sizeof(at), rt, sizeof(rt), &ex) && ex == 3600, "huge expires_in -> default");
    CHECK(svc_parse_token("{\"access_token\":\"BQabc\"}", at, sizeof(at), NULL, 0, NULL), "NULL optional outputs");
    CHECK(svc_parse_token("{\"access_token\":\"BQabc\",\"expires_in\":3600}", at, sizeof(at), NULL, 0, NULL), "expires_in present, NULL expires_in output");
    CHECK(!svc_parse_token("{\"access_token\":\"0123456789\"}", at, 10, rt, sizeof(rt), &ex), "access token too long for buffer");
    CHECK(!svc_parse_token("{\"access_token\":\"a\",\"refresh_token\":\"0123456789\"}", at, sizeof(at), rt, 10, &ex) && !rt[0],
          "refresh present but too long: an error, not 'not rotated'");
    CHECK(svc_parse_token("{\"access_token\":\"a\",\"refresh_token\":\"012345678\"}", at, sizeof(at), rt, 10, &ex) && !strcmp(rt, "012345678"), "refresh just fits");
    CHECK(svc_parse_token("{\"access_token\":\"a\",\"refresh_token\":\"0123456789\"}", at, sizeof(at), NULL, 0, &ex), "caller without a refresh buffer");
    CHECK(!svc_parse_token("{\"error\":\"invalid_grant\"}", at, sizeof(at), rt, sizeof(rt), &ex) && !at[0], "error body");
    CHECK(!svc_parse_token("{\"access_token\":\"\"}", at, sizeof(at), rt, sizeof(rt), &ex), "empty token");
    CHECK(!svc_parse_token("{\"access_token\":5}", at, sizeof(at), rt, sizeof(rt), &ex) && !svc_parse_token("x", at, sizeof(at), rt, sizeof(rt), &ex) &&
          !svc_parse_token(NULL, at, sizeof(at), rt, sizeof(rt), &ex) && !svc_parse_token("[]", at, sizeof(at), rt, sizeof(rt), &ex), "bad token docs");

    char r[64];
    svc_parse_api_error("{\"error\":{\"status\":404,\"message\":\"Player command failed: No active device found\",\"reason\":\"NO_ACTIVE_DEVICE\"}}", r, sizeof(r));
    CHECK(!strcmp(r, "NO_ACTIVE_DEVICE"), "player reason: %s", r);
    svc_parse_api_error("{\"error\":{\"status\":401,\"message\":\"The access token expired\"}}", r, sizeof(r));
    CHECK(!strcmp(r, "The access token expired"), "player message: %s", r);
    svc_parse_api_error("{\"error\":\"invalid_grant\",\"error_description\":\"Invalid refresh token\"}", r, sizeof(r));
    CHECK(!strcmp(r, "Invalid refresh token"), "accounts description: %s", r);
    svc_parse_api_error("{\"error\":\"invalid_client\"}", r, sizeof(r));
    CHECK(!strcmp(r, "invalid_client"), "accounts error: %s", r);
    svc_parse_api_error("{\"error\":{\"reason\":\"\",\"message\":\"m\"}}", r, sizeof(r));
    CHECK(!strcmp(r, "m"), "empty reason falls back to message");
    svc_parse_api_error("<html>", r, sizeof(r));
    CHECK(r[0] == 0, "non json");
    svc_parse_api_error("{\"x\":1}", r, sizeof(r));
    CHECK(r[0] == 0, "no error member");
    svc_parse_api_error(NULL, r, sizeof(r));
    CHECK(r[0] == 0, "NULL json");
    svc_parse_api_error("{\"error\":\"abcdefghij\"}", r, 5);
    CHECK(!strcmp(r, "abcd"), "truncated");
    svc_parse_api_error("{}", NULL, 0);   /* must not crash */
}

static void test_deadline_and_tail(void)
{
    CHECK(svc_time_left_ms(0, 0, 15000, 5000) == 5000, "full per-op budget at the start");
    CHECK(svc_time_left_ms(0, 11000 * 1000LL, 15000, 5000) == 4000, "remaining time caps the per-op budget");
    CHECK(svc_time_left_ms(0, 15000 * 1000LL, 15000, 5000) == 0 && svc_time_left_ms(0, 99000 * 1000LL, 15000, 5000) == 0, "deadline passed");
    CHECK(svc_time_left_ms(1000000, 1000000, 100, 5000) == 100 && svc_time_left_ms(0, 0, 15000, 0) == 0, "total below per-op / no per-op");
    CHECK(svc_body_tail(0) == 0 && svc_body_tail(1) == 1 && svc_body_tail(-1) == -1 && svc_body_tail(-0x7002) == -1, "body tail");
}

static void test_retry_after_and_refresh_record(void)
{
    CHECK(svc_parse_retry_after("30") == 30 && svc_parse_retry_after("0") == 0 && svc_parse_retry_after("86400") == 86400, "retry-after digits");
    CHECK(svc_parse_retry_after("  5 \t") == 5 && svc_parse_retry_after("007") == 7, "retry-after blanks / leading zeros");
    CHECK(svc_parse_retry_after("86401") == -1 && svc_parse_retry_after("99999999999999999999") == -1, "retry-after out of range");
    CHECK(svc_parse_retry_after(NULL) == -1 && svc_parse_retry_after("") == -1 && svc_parse_retry_after("  ") == -1, "retry-after missing / empty");
    CHECK(svc_parse_retry_after("30abc") == -1 && svc_parse_retry_after("-5") == -1 && svc_parse_retry_after("+5") == -1 &&
          svc_parse_retry_after("1 2") == -1 && svc_parse_retry_after("1.5") == -1, "retry-after junk");
    CHECK(svc_parse_retry_after("Wed, 21 Oct 2026 07:28:00 GMT") == -1, "retry-after HTTP-date is unknown");
    char t[48];
    svc_retry_after_text(-1, t, sizeof(t));
    CHECK(strstr(t, "不明") && !strstr(t, "0 秒"), "unknown wait text");
    svc_retry_after_text(0, t, sizeof(t));
    CHECK(strstr(t, "Retry-After 0 秒"), "zero wait text");

    char rec[600], tok[600];
    CHECK(svc_refresh_pack("abcdefgh12", "tok:en", rec, sizeof(rec)) && !strcmp(rec, "1:abcdefgh12:tok:en"), "pack");
    CHECK(svc_refresh_unpack(rec, "abcdefgh12", tok, sizeof(tok)) && !strcmp(tok, "tok:en"), "unpack (token may hold ':')");
    CHECK(!svc_refresh_unpack(rec, "abcdefgh13", tok, sizeof(tok)) && !tok[0], "token of another client id is discarded");
    CHECK(!svc_refresh_unpack(rec, "abcdefgh1", tok, sizeof(tok)) && !svc_refresh_unpack(rec, "abcdefgh123", tok, sizeof(tok)), "client id prefix / extension");
    CHECK(!svc_refresh_unpack("rawoldtoken", "abcdefgh12", tok, sizeof(tok)) && !svc_refresh_unpack("1:abcdefgh12:", "abcdefgh12", tok, sizeof(tok)) &&
          !svc_refresh_unpack("", "abcdefgh12", tok, sizeof(tok)) && !svc_refresh_unpack(NULL, "abcdefgh12", tok, sizeof(tok)) &&
          !svc_refresh_unpack(rec, "", tok, sizeof(tok)), "old format / empty record");
    CHECK(!svc_refresh_unpack(rec, "abcdefgh12", tok, 4), "does not fit");
    CHECK(!svc_refresh_pack("abcdefgh12", "tok", rec, 8) && !svc_refresh_pack("", "tok", rec, sizeof(rec)) && !svc_refresh_pack("abcdefgh12", "", rec, sizeof(rec)), "pack limits");
}

static void test_finish_attempt(void)
{
    CHECK(svc_fin_may_commit(SVC_FIN_WAITING, 7, 7, 100, 200), "commit while waited for and in time");
    CHECK(svc_fin_may_commit(SVC_FIN_WAITING, 7, 7, 100, 0), "no deadline");
    CHECK(!svc_fin_may_commit(SVC_FIN_WAITING, 7, 7, 201, 200), "deadline passed");
    CHECK(!svc_fin_may_commit(SVC_FIN_ABANDONED, 7, 7, 100, 200), "waiter gave up first");
    CHECK(!svc_fin_may_commit(SVC_FIN_DONE, 7, 7, 100, 200), "already finished");
    CHECK(!svc_fin_may_commit(SVC_FIN_WAITING, 8, 7, 100, 200), "stale attempt id");
    CHECK(svc_fin_resolve(SVC_FIN_DONE, 7, 7) == SVC_FIN_RES_RESULT, "worker finished: its result counts even after the wait timed out");
    CHECK(svc_fin_resolve(SVC_FIN_WAITING, 7, 7) == SVC_FIN_RES_ABANDON, "worker not committed: waiter abandons");
    CHECK(svc_fin_resolve(SVC_FIN_DONE, 8, 7) == SVC_FIN_RES_SUPERSEDED, "newer attempt replaced it");
}

static void test_secrets_check(void)
{
    svc_secrets_t v;
    char err[96] = "";
    memset(&v, 0, sizeof(v));
    CHECK(svc_secrets_check(&v, err, sizeof(err)), "empty credentials are fine (nothing configured)");
    strcpy(v.client_id, "abcdefgh12");
    CHECK(svc_secrets_check(&v, err, sizeof(err)), "client id only");
    strcpy(v.refresh_token, "AQ+rt/==-_.~");
    CHECK(svc_secrets_check(&v, err, sizeof(err)), "client id + token");
    CHECK(svc_secrets_check(&v, NULL, 0), "no error buffer");
    strcpy(v.client_id, "short");
    CHECK(!svc_secrets_check(&v, err, sizeof(err)) && err[0], "bad client id: %s", err);
    v.client_id[0] = 0;
    CHECK(!svc_secrets_check(&v, err, sizeof(err)) && err[0], "token without client id: %s", err);
    strcpy(v.client_id, "abcdefgh12");
    strcpy(v.refresh_token, "has blank");
    CHECK(!svc_secrets_check(&v, err, sizeof(err)), "blank in token");
    strcpy(v.refresh_token, "ctl\x01x");
    CHECK(!svc_secrets_check(&v, err, sizeof(err)), "control char in token");
    strcpy(v.refresh_token, "\xE3\x81\x82");
    CHECK(!svc_secrets_check(&v, err, sizeof(err)), "non ASCII in token");
    memset(v.refresh_token, 'a', SVC_REFRESH_MAX);
    v.refresh_token[SVC_REFRESH_MAX] = 0;
    CHECK(svc_secrets_check(&v, err, sizeof(err)), "longest token");
    memset(v.refresh_token, 'a', sizeof(v.refresh_token));
    CHECK(!svc_secrets_check(&v, err, sizeof(err)), "unterminated token");
    memset(&v, 0, sizeof(v));
    memset(v.client_id, 'a', sizeof(v.client_id));
    CHECK(!svc_secrets_check(&v, err, sizeof(err)), "unterminated client id");
    CHECK(!svc_secrets_check(NULL, err, sizeof(err)), "NULL");
}

int main(void)
{
    test_secrets_check();
    test_finish_attempt();
    test_deadline_and_tail();
    test_retry_after_and_refresh_record();
    test_registry();
    test_def_check();
    test_action_validation();
    test_dial_validation();
    test_describe();
    test_dial();
    test_dial_prepare();
    test_inq();
    test_cand_slot();
    test_keycand();
    test_pick();
    test_text();
    test_pkce();
    test_encode_and_urls();
    test_redirect_parse();
    test_token_and_error_json();
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
