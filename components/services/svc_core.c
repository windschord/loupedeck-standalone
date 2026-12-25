#include "svc_core.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SET_ERR(...) do { if (err && err_len) { snprintf(err, err_len, __VA_ARGS__); } } while (0)

/* ---------------------------------------------------------------- text helpers */

/* strlcpy that never cuts a UTF-8 sequence in half. */
void svc_utf8_copy(char *dst, size_t cap, const char *src)
{
    if (cap == 0) {
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

/* Cut a (user supplied) string for an error text at a character boundary. */
static const char *u8cut(char *buf, size_t cap, const char *s)
{
    svc_utf8_copy(buf, cap, s ? s : "?");
    return buf;
}

static const char *str_of(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}


static bool id_valid(const char *s)
{
    if (!s || !s[0] || strlen(s) > SVC_ID_MAX) {
        return false;
    }
    for (; *s; s++) {
        if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_')) {
            return false;
        }
    }
    return true;
}

void svc_utf8_clip(char *dst, size_t cap, const char *src, int max_chars)
{
    if (!dst || cap == 0) {
        return;
    }
    dst[0] = 0;
    if (!src) {
        return;
    }
    size_t o = 0;
    int chars = 0;
    const unsigned char *p = (const unsigned char *)src;
    while (*p) {
        size_t l = (*p < 0x80) ? 1 : ((*p & 0xE0) == 0xC0) ? 2 : ((*p & 0xF0) == 0xE0) ? 3 : ((*p & 0xF8) == 0xF0) ? 4 : 1;
        bool broken = false;
        for (size_t i = 1; i < l; i++) {
            if ((p[i] & 0xC0) != 0x80) {   /* truncated sequence: never copy the partial character */
                broken = true;
                break;
            }
        }
        if (broken) {
            if (o + 3 + 1 <= cap) {
                memcpy(dst + o, "\xE2\x80\xA6", 3);
                o += 3;
            }
            break;
        }
        bool more = p[l] != 0;
        /* room for this character and, when the text goes on, for the "…" (3 bytes) */
        if (chars >= max_chars || o + l + (more ? 3 : 0) + 1 > cap) {
            if (o + 3 + 1 <= cap) {
                memcpy(dst + o, "\xE2\x80\xA6", 3);
                o += 3;
            }
            break;
        }
        memcpy(dst + o, p, l);
        o += l;
        p += l;
        chars++;
    }
    dst[o] = 0;
}

void svc_dial_label(char *dst, size_t cap, const char *mode_label, const char *text)
{
    if (!dst || cap == 0) {
        return;
    }
    char clipped[96];
    svc_utf8_clip(clipped, sizeof(clipped), text ? text : "", 18);
    if (clipped[0]) {
        snprintf(dst, cap, "%s\n%s", mode_label ? mode_label : "", clipped);
    } else {
        snprintf(dst, cap, "%s", mode_label ? mode_label : "");
    }
    if (strlen(dst) > 47) {   /* config label limit (47 bytes) */
        size_t n = 47;
        while (n > 0 && ((unsigned char)dst[n] & 0xC0) == 0x80) {
            n--;
        }
        dst[n] = 0;
    }
}

void svc_format_time(char *dst, size_t cap, int seconds)
{
    if (seconds < 0) {
        seconds = 0;
    }
    if (seconds >= 3600) {
        snprintf(dst, cap, "%d:%02d:%02d", seconds / 3600, (seconds / 60) % 60, seconds % 60);
    } else {
        snprintf(dst, cap, "%d:%02d", seconds / 60, seconds % 60);
    }
}

/* ---------------------------------------------------------------- registry */

static const svc_service_t *s_reg[SVC_MAX_SERVICES];
static int s_nreg;

static int count_choices(const char *c)
{
    if (!c || !c[0]) {
        return 0;
    }
    int n = 1;
    for (; *c; c++) {
        n += *c == '|';
    }
    return n;
}

static bool params_def_check(const svc_param_t *p, size_t np, const char *who, char *err, size_t err_len)
{
    if (np > 0 && !p) {
        SET_ERR("%s: params missing", who);
        return false;
    }
    for (size_t i = 0; i < np; i++) {
        if (!id_valid(p[i].name) || !p[i].label || !p[i].label[0]) {
            SET_ERR("%s: parameter %zu needs a [a-z0-9_] name and a label", who, i);
            return false;
        }
        for (size_t j = 0; j < i; j++) {
            if (!strcmp(p[i].name, p[j].name)) {
                SET_ERR("%s: duplicate parameter %s", who, p[i].name);
                return false;
            }
        }
        if (p[i].type == SVC_P_INT && (p[i].min > p[i].max || p[i].def < p[i].min || p[i].def > p[i].max)) {
            SET_ERR("%s.%s: bad int range/default", who, p[i].name);
            return false;
        }
        if (p[i].type == SVC_P_ENUM) {
            int n = count_choices(p[i].choices);
            if (n < 1 || (p[i].choice_labels && count_choices(p[i].choice_labels) != n)) {
                SET_ERR("%s.%s: enum choices/labels mismatch", who, p[i].name);
                return false;
            }
            const char *c = p[i].choices;   /* every value must be exposable verbatim by describe (the Web UI sends it back) */
            while (c && *c) {
                const char *ce = strchr(c, '|');
                if ((ce ? (size_t)(ce - c) : strlen(c)) > SVC_ENUM_VALUE_MAX) {
                    SET_ERR("%s.%s: enum value longer than %d bytes", who, p[i].name, SVC_ENUM_VALUE_MAX);
                    return false;
                }
                c = ce ? ce + 1 : NULL;
            }
        }
        if ((int)p[i].type < 0 || p[i].type > SVC_P_URILIST) {
            SET_ERR("%s.%s: bad type", who, p[i].name);
            return false;
        }
    }
    return true;
}

bool svc_def_check(const svc_service_t *s, char *err, size_t err_len)
{
    if (!s || !id_valid(s->id) || !s->name || !s->name[0]) {
        SET_ERR("service needs a [a-z0-9_]{1,%d} id and a name", SVC_SERVICE_ID_MAX);
        return false;
    }
    if (strlen(s->id) > SVC_SERVICE_ID_MAX) {   /* NVS namespace "svc_<id>" is limited to 15 characters */
        SET_ERR("service id '%s' is longer than %d characters (NVS namespace limit)", s->id, SVC_SERVICE_ID_MAX);
        return false;
    }
    if (s->auth == SVC_AUTH_OAUTH_PKCE &&
        (!s->oauth || !s->oauth->authorize_url || !s->oauth->token_url || !s->oauth->redirect_uri)) {
        SET_ERR("%s: oauth_pkce needs authorize_url, token_url and redirect_uri", s->id);
        return false;
    }
    if ((s->nops && !s->ops) || (s->nmodes && !s->modes) || (s->nops && !s->exec)) {
        SET_ERR("%s: ops/modes/exec missing", s->id);
        return false;
    }
    if (s->nmodes && (!s->dial_enter || !s->dial_step || !s->dial_count || !s->dial_current || !s->dial_apply || !s->dial_view)) {
        SET_ERR("%s: dial hooks missing", s->id);
        return false;
    }
    char who[48];
    for (int i = 0; i < s->nops; i++) {
        const svc_op_t *o = &s->ops[i];
        if (!id_valid(o->id) || !o->label || !o->label[0]) {
            SET_ERR("%s: op %d needs a [a-z0-9_] id and a label", s->id, i);
            return false;
        }
        for (int j = 0; j < i; j++) {
            if (!strcmp(o->id, s->ops[j].id)) {
                SET_ERR("%s: duplicate op %s", s->id, o->id);
                return false;
            }
        }
        snprintf(who, sizeof(who), "%s/%s", s->id, o->id);
        if (!params_def_check(o->params, o->nparams, who, err, err_len)) {
            return false;
        }
    }
    for (int i = 0; i < s->nmodes; i++) {
        const svc_mode_t *m = &s->modes[i];
        if (!id_valid(m->id) || !m->label || !m->label[0] || (m->kind != SVC_MODE_DELTA && m->kind != SVC_MODE_SELECT)) {
            SET_ERR("%s: mode %d needs a [a-z0-9_] id, a label and a kind", s->id, i);
            return false;
        }
        for (int j = 0; j < i; j++) {
            if (!strcmp(m->id, s->modes[j].id)) {
                SET_ERR("%s: duplicate mode %s", s->id, m->id);
                return false;
            }
        }
        snprintf(who, sizeof(who), "%s/mode:%s", s->id, m->id);
        if (!params_def_check(m->params, m->nparams, who, err, err_len)) {
            return false;
        }
    }
    return true;
}

int svc_registry_add(const svc_service_t *s, char *err, size_t err_len)
{
    if (!svc_def_check(s, err, err_len)) {
        return -1;
    }
    if (svc_find(s->id)) {
        SET_ERR("%s: already registered", s->id);
        return -1;
    }
    if (s_nreg >= SVC_MAX_SERVICES) {
        SET_ERR("service table full");
        return -1;
    }
    s_reg[s_nreg] = s;
    return s_nreg++;
}

const svc_service_t *svc_find(const char *id)
{
    for (int i = 0; id && i < s_nreg; i++) {
        if (!strcmp(s_reg[i]->id, id)) {
            return s_reg[i];
        }
    }
    return NULL;
}

int svc_count(void)
{
    return s_nreg;
}

const svc_service_t *svc_at(int i)
{
    return (i >= 0 && i < s_nreg) ? s_reg[i] : NULL;
}

int svc_index(const svc_service_t *s)
{
    for (int i = 0; s && i < s_nreg; i++) {
        if (s_reg[i] == s) {
            return i;
        }
    }
    return -1;
}

void svc_registry_reset(void)
{
    memset(s_reg, 0, sizeof(s_reg));
    s_nreg = 0;
}

const svc_op_t *svc_find_op(const svc_service_t *s, const char *id)
{
    for (int i = 0; s && id && i < s->nops; i++) {
        if (!strcmp(s->ops[i].id, id)) {
            return &s->ops[i];
        }
    }
    return NULL;
}

const svc_mode_t *svc_find_mode(const svc_service_t *s, const char *id)
{
    for (int i = 0; s && id && i < s->nmodes; i++) {
        if (!strcmp(s->modes[i].id, id)) {
            return &s->modes[i];
        }
    }
    return NULL;
}

/* ---------------------------------------------------------------- validation */

const svc_param_t *svc_find_param(const svc_param_t *p, size_t np, const char *name)
{
    for (size_t i = 0; name && i < np; i++) {
        if (!strcmp(p[i].name, name)) {
            return &p[i];
        }
    }
    return NULL;
}

static bool enum_has(const char *choices, const char *v)
{
    size_t vl = strlen(v);
    const char *c = choices;
    while (c && *c) {
        const char *e = strchr(c, '|');
        size_t l = e ? (size_t)(e - c) : strlen(c);
        if (l == vl && !strncmp(c, v, l)) {
            return true;
        }
        c = e ? e + 1 : NULL;
    }
    return false;
}

static bool str_ok(const svc_param_t *p, const cJSON *v, const char *who, char *err, size_t err_len)
{
    int max = p->max_len > 0 ? p->max_len : SVC_STR_DEFAULT_MAX;
    if (!cJSON_IsString(v) || !v->valuestring[0] || strlen(v->valuestring) > (size_t)max) {
        SET_ERR("%s: %s は 1〜%d バイトの文字列にしてください", who, p->name, max);
        return false;
    }
    if (p->check) {
        char sub[96] = "";
        if (!p->check(v->valuestring, sub, sizeof(sub))) {
            SET_ERR("%s: %s: %s", who, p->name, sub[0] ? sub : "値が不正です");
            return false;
        }
    }
    return true;
}

bool svc_params_validate(const svc_param_t *p, size_t np, const cJSON *obj, const char *const *skip, const char *who,
                         char *err, size_t err_len)
{
    if (!cJSON_IsObject(obj)) {
        SET_ERR("%s: object expected", who);
        return false;
    }
    const cJSON *it;
    cJSON_ArrayForEach(it, obj) {
        bool known = svc_find_param(p, np, it->string) != NULL;
        for (size_t i = 0; !known && skip && skip[i]; i++) {
            known = it->string && !strcmp(skip[i], it->string);
        }
        if (!known) {
            char k[33];
            SET_ERR("%s: 不明なパラメータ \"%s\"", who, u8cut(k, sizeof(k), it->string));
            return false;
        }
    }
    for (size_t i = 0; i < np; i++) {
        const cJSON *v = cJSON_GetObjectItem(obj, p[i].name);
        if (!v) {
            if (p[i].required) {
                SET_ERR("%s: %s は必須です", who, p[i].name);
                return false;
            }
            continue;
        }
        switch (p[i].type) {
        case SVC_P_INT:
            if (!cJSON_IsNumber(v) || v->valuedouble < p[i].min || v->valuedouble > p[i].max ||
                v->valuedouble != (double)(int)v->valuedouble) {
                SET_ERR("%s: %s は %d〜%d の整数にしてください", who, p[i].name, p[i].min, p[i].max);
                return false;
            }
            break;
        case SVC_P_ENUM:
            if (!cJSON_IsString(v) || !enum_has(p[i].choices, v->valuestring)) {
                SET_ERR("%s: %s は %s のいずれかにしてください", who, p[i].name, p[i].choices);
                return false;
            }
            break;
        case SVC_P_STRING:
        case SVC_P_URI:
            if (!str_ok(&p[i], v, who, err, err_len)) {
                return false;
            }
            break;
        case SVC_P_URILIST: {
            int maxi = p[i].max_items > 0 ? p[i].max_items : SVC_LIST_DEFAULT_MAX;
            int n = cJSON_IsArray(v) ? cJSON_GetArraySize(v) : 0;
            if (n < 1 || n > maxi) {
                SET_ERR("%s: %s は 1〜%d 件の配列にしてください", who, p[i].name, maxi);
                return false;
            }
            const cJSON *e;
            cJSON_ArrayForEach(e, v) {
                if (!str_ok(&p[i], e, who, err, err_len)) {
                    return false;
                }
            }
            break;
        }
        }
    }
    return true;
}

int svc_param_int(const cJSON *obj, const svc_param_t *p)
{
    const cJSON *v = cJSON_GetObjectItem(obj, p->name);
    return cJSON_IsNumber(v) ? (int)v->valuedouble : p->def;
}

const char *svc_param_str(const cJSON *obj, const char *name)
{
    const cJSON *v = cJSON_GetObjectItem(obj, name);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

bool svc_validate_action(const cJSON *a, char *err, size_t err_len)
{
    const cJSON *sv = cJSON_GetObjectItem(a, "service");
    const cJSON *op = cJSON_GetObjectItem(a, "op");
    if (!cJSON_IsString(sv) || !cJSON_IsString(op)) {
        SET_ERR("service アクションには service と op (文字列) が必要です");
        return false;
    }
    const svc_service_t *s = svc_find(sv->valuestring);
    if (!s) {
        char k[21];
        SET_ERR("未知のサービスです: %s", u8cut(k, sizeof(k), sv->valuestring));
        return false;
    }
    const svc_op_t *o = svc_find_op(s, op->valuestring);   /* internal ops (leading '_') are not in the table */
    if (!o) {
        char k[25];
        SET_ERR("%s: 未知の操作です: %s", s->id, u8cut(k, sizeof(k), op->valuestring));
        return false;
    }
    char who[48];
    snprintf(who, sizeof(who), "%s/%s", s->id, o->id);
    static const char *const skip[] = { "type", "service", "op", NULL };
    return svc_params_validate(o->params, o->nparams, a, skip, who, err, err_len);
}

bool svc_validate_dial(const cJSON *d, char *err, size_t err_len)
{
    const cJSON *sv = cJSON_GetObjectItem(d, "service");
    const cJSON *modes = cJSON_GetObjectItem(d, "modes");
    if (!cJSON_IsObject(d) || !cJSON_IsString(sv) || !cJSON_IsArray(modes)) {
        SET_ERR("dial には service (文字列) と modes (配列) が必要です");
        return false;
    }
    const svc_service_t *s = svc_find(sv->valuestring);
    if (!s || s->nmodes == 0) {
        char k[21];
        SET_ERR("ダイヤルに使えないサービスです: %s", u8cut(k, sizeof(k), sv->valuestring));
        return false;
    }
    static const char *const skip_top[] = { "type", "service", "modes", NULL };
    const cJSON *it;
    cJSON_ArrayForEach(it, d) {
        bool known = false;
        for (size_t i = 0; skip_top[i]; i++) {
            known = known || (it->string && !strcmp(skip_top[i], it->string));
        }
        if (!known) {
            char k[33];
            SET_ERR("dial: 不明なキー \"%s\"", u8cut(k, sizeof(k), it->string));
            return false;
        }
    }
    int n = cJSON_GetArraySize(modes);
    if (n < 1 || n > SVC_DIAL_MAX_MODES) {
        SET_ERR("dial.modes は 1〜%d 件にしてください", SVC_DIAL_MAX_MODES);
        return false;
    }
    const char *seen[SVC_DIAL_MAX_MODES];
    int ns = 0;
    cJSON_ArrayForEach(it, modes) {
        const cJSON *id = cJSON_GetObjectItem(it, "mode");
        const svc_mode_t *m = cJSON_IsString(id) ? svc_find_mode(s, id->valuestring) : NULL;
        if (!m) {
            SET_ERR("dial.modes: 未知のモードです (%s)", cJSON_IsString(id) ? id->valuestring : "mode 未指定");
            return false;
        }
        for (int j = 0; j < ns; j++) {
            if (!strcmp(seen[j], m->id)) {
                SET_ERR("dial.modes: モード %s が重複しています", m->id);
                return false;
            }
        }
        seen[ns++] = m->id;
        char who[48];
        snprintf(who, sizeof(who), "%s/mode:%s", s->id, m->id);
        static const char *const skip[] = { "mode", NULL };
        if (!svc_params_validate(m->params, m->nparams, it, skip, who, err, err_len)) {
            return false;
        }
    }
    return true;
}

/* ---------------------------------------------------------------- description for the Web UI */

static cJSON *describe_params(const svc_param_t *p, size_t np)
{
    cJSON *arr = cJSON_CreateArray();
    static const char *const TYPES[] = { "int", "string", "enum", "uri", "urilist" };
    for (size_t i = 0; arr && i < np; i++) {
        cJSON *o = cJSON_CreateObject();
        if (!o) {
            break;
        }
        cJSON_AddStringToObject(o, "name", p[i].name);
        cJSON_AddStringToObject(o, "label", p[i].label);
        cJSON_AddStringToObject(o, "type", TYPES[p[i].type]);
        cJSON_AddBoolToObject(o, "required", p[i].required);
        if (p[i].type == SVC_P_INT) {
            cJSON_AddNumberToObject(o, "min", p[i].min);
            cJSON_AddNumberToObject(o, "max", p[i].max);
            cJSON_AddNumberToObject(o, "default", p[i].def);
        } else if (p[i].type == SVC_P_ENUM) {
            cJSON *ch = cJSON_AddArrayToObject(o, "choices");
            const char *c = p[i].choices, *l = p[i].choice_labels;
            while (ch && c && *c) {
                const char *ce = strchr(c, '|');
                size_t cl = ce ? (size_t)(ce - c) : strlen(c);
                cJSON *e = cJSON_CreateObject();
                char val[SVC_ENUM_VALUE_MAX + 1], lab[96];
                snprintf(val, sizeof(val), "%.*s", (int)cl, c);
                if (l && *l) {
                    const char *le = strchr(l, '|');
                    size_t ll = le ? (size_t)(le - l) : strlen(l);
                    snprintf(lab, sizeof(lab), "%.*s", (int)ll, l);
                    l = le ? le + 1 : NULL;
                } else {
                    snprintf(lab, sizeof(lab), "%s", val);
                }
                cJSON_AddStringToObject(e, "value", val);
                cJSON_AddStringToObject(e, "label", lab);
                cJSON_AddItemToArray(ch, e);
                c = ce ? ce + 1 : NULL;
            }
        } else {
            cJSON_AddNumberToObject(o, "max_len", p[i].max_len > 0 ? p[i].max_len : SVC_STR_DEFAULT_MAX);
            if (p[i].type == SVC_P_URILIST) {
                cJSON_AddNumberToObject(o, "max_items", p[i].max_items > 0 ? p[i].max_items : SVC_LIST_DEFAULT_MAX);
            }
        }
        if (p[i].hint) {
            cJSON_AddStringToObject(o, "hint", p[i].hint);
        }
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}

cJSON *svc_describe(const svc_service_t *s)
{
    cJSON *j = cJSON_CreateObject();
    if (!j || !s) {
        cJSON_Delete(j);
        return NULL;
    }
    static const char *const AUTH[] = { "none", "oauth_pkce", "token" };
    cJSON_AddStringToObject(j, "id", s->id);
    cJSON_AddStringToObject(j, "name", s->name);
    cJSON_AddStringToObject(j, "auth", AUTH[s->auth]);
    if (s->oauth && s->oauth->redirect_uri) {
        cJSON_AddStringToObject(j, "redirect_uri", s->oauth->redirect_uri);
    }
    cJSON_AddStringToObject(j, "setup_help", s->setup_help ? s->setup_help : "");
    cJSON *ops = cJSON_AddArrayToObject(j, "ops");
    for (int i = 0; ops && i < s->nops; i++) {
        const svc_op_t *o = &s->ops[i];
        cJSON *e = cJSON_CreateObject();
        if (!e) {
            break;
        }
        cJSON_AddStringToObject(e, "id", o->id);
        cJSON_AddStringToObject(e, "label", o->label);
        cJSON *in = cJSON_AddArrayToObject(e, "inputs");
        if (in && (o->inputs & SVC_IN_KEY)) {
            cJSON_AddItemToArray(in, cJSON_CreateString("key"));
        }
        if (in && (o->inputs & SVC_IN_KNOB_ROTATE)) {
            cJSON_AddItemToArray(in, cJSON_CreateString("rotate"));
        }
        if (in && (o->inputs & SVC_IN_KNOB_PRESS)) {
            cJSON_AddItemToArray(in, cJSON_CreateString("press"));
        }
        cJSON_AddItemToObject(e, "params", describe_params(o->params, o->nparams));
        cJSON_AddItemToArray(ops, e);
    }
    cJSON *modes = cJSON_AddArrayToObject(j, "modes");
    for (int i = 0; modes && i < s->nmodes; i++) {
        const svc_mode_t *m = &s->modes[i];
        cJSON *e = cJSON_CreateObject();
        if (!e) {
            break;
        }
        cJSON_AddStringToObject(e, "id", m->id);
        cJSON_AddStringToObject(e, "label", m->label);
        cJSON_AddStringToObject(e, "kind", m->kind == SVC_MODE_SELECT ? "select" : "delta");
        cJSON_AddItemToObject(e, "params", describe_params(m->params, m->nparams));
        cJSON_AddItemToArray(modes, e);
    }
    return j;
}

/* ---------------------------------------------------------------- dial state machine */

#define DIAL_ACC_MAX 1000

static bool due(uint64_t now, uint64_t at)
{
    return now >= at;
}

void svc_dial_init(svc_dial_t *d, const svc_mode_t *const *modes, int n)
{
    memset(d, 0, sizeof(*d));
    if (n < 1) {
        n = 1;
    }
    if (n > SVC_DIAL_MAX_MODES) {
        n = SVC_DIAL_MAX_MODES;
    }
    d->n = n;
    d->cand = -1;
    for (int i = 0; i < n; i++) {
        d->kind[i] = modes ? modes[i]->kind : SVC_MODE_DELTA;
        d->flush_ms[i] = modes ? modes[i]->flush_ms : 0;
    }
}

static void dial_flush(svc_dial_t *d, const svc_dial_cb_t *cb, uint64_t now)
{
    if (d->acc == 0) {
        return;
    }
    d->inflight = d->acc;
    d->acc = 0;
    d->last_flush = now;
    d->has_flushed = true;
    cb->changed(cb->ctx);   /* the value being sent stays on screen while the (blocking) request runs */
    cb->step(cb->ctx, d->cur, d->inflight);
    d->inflight = 0;
    cb->changed(cb->ctx);
}

/* The candidate stays highlighted when the commit failed (the user can press again). REQ-0046 */
static svc_dial_press_t dial_commit(svc_dial_t *d, const svc_dial_cb_t *cb, uint64_t now)
{
    bool done = cb->apply(cb->ctx, d->cur, d->cand);
    if (done) {
        d->cand = -1;
        d->cand_pending = false;
    } else {
        d->cancel_at = now + d->flush_ms[d->cur];
    }
    cb->changed(cb->ctx);
    return done ? SVC_DIAL_COMMIT : SVC_DIAL_COMMIT_FAILED;
}

void svc_dial_start(svc_dial_t *d, const svc_dial_cb_t *cb, uint64_t now)
{
    d->enter_at = now;
    cb->enter(cb->ctx, d->cur);
    cb->changed(cb->ctx);
}

/* A new choice starts: load the list it is made from when that is needed. false: there is none (yet). REQ-0047 */
static bool dial_load(svc_dial_t *d, const svc_dial_cb_t *cb, uint64_t now)
{
    if (!cb->prepare(cb->ctx, d->cur, false)) {
        d->prep_failed = false;
        return true;
    }
    if (d->prep_failed && !due(now, d->enter_at + SVC_DIAL_REENTER_MS)) {
        return false;
    }
    d->loading = true;
    d->enter_at = now;
    cb->changed(cb->ctx);
    cb->prepare(cb->ctx, d->cur, true);
    d->loading = false;
    d->prep_ran = true;
    /* still wanted = it did not get to it (busy, replaced config): the list that is there is not the one asked for */
    d->prep_failed = cb->prepare(cb->ctx, d->cur, false) || cb->count(cb->ctx, d->cur) <= 0;
    cb->changed(cb->ctx);
    return !d->prep_failed;
}

void svc_dial_rotate(svc_dial_t *d, const svc_dial_cb_t *cb, int delta, uint64_t now)
{
    if (delta == 0) {
        return;
    }
    if (d->kind[d->cur] == SVC_MODE_DELTA) {
        long v = (long)d->acc + delta;
        d->acc = v > DIAL_ACC_MAX ? DIAL_ACC_MAX : (v < -DIAL_ACC_MAX ? -DIAL_ACC_MAX : (int)v);
        if (!d->has_flushed || due(now, d->last_flush + d->flush_ms[d->cur])) {
            dial_flush(d, cb, now);
        } else {
            cb->changed(cb->ctx);
        }
        return;
    }
    if (!d->cand_pending && cb->prepare && !dial_load(d, cb, now)) {
        return;
    }
    int n = cb->count(cb->ctx, d->cur);
    if (n <= 0 && due(now, d->enter_at + SVC_DIAL_REENTER_MS)) {   /* the list never loaded (offline at boot?): try again */
        d->enter_at = now;
        cb->enter(cb->ctx, d->cur);
        n = cb->count(cb->ctx, d->cur);
        cb->changed(cb->ctx);
    }
    if (n <= 0) {
        if (d->cand_pending) {
            svc_dial_cancel(d, cb, now);   /* the list is gone */
        }
        return;
    }
    if (d->cand < 0 || d->cand >= n) {
        int c = cb->current(cb->ctx, d->cur);
        d->cand = (c >= 0 && c < n) ? c : (delta > 0 ? -1 : 0);   /* nothing active: the first tick shows the first (or last) item */
    }
    long c = (long)(d->cand + delta % n) % n;   /* wraps around the list */
    d->cand = (int)(c < 0 ? c + n : c);
    d->cand_pending = true;
    d->cancel_at = now + d->flush_ms[d->cur];
    cb->changed(cb->ctx);
}

bool svc_dial_press_idle(const svc_dial_t *d)
{
    return d->n == 1 && !d->cand_pending;
}

svc_dial_press_t svc_dial_press(svc_dial_t *d, const svc_dial_cb_t *cb, bool acted, uint64_t now)
{
    if (d->cand_pending) {
        return dial_commit(d, cb, now);   /* the press chose what is shown; the mode stays, so the list can be browsed on */
    }
    if (d->kind[d->cur] == SVC_MODE_DELTA) {
        dial_flush(d, cb, now);
    }
    bool idle = svc_dial_press_idle(d);
    if (idle && acted && (d->kind[d->cur] == SVC_MODE_DELTA || !due(now, d->enter_at + SVC_DIAL_REFRESH_MS))) {
        return SVC_DIAL_IDLE;   /* the press was used by the knob's own action: do not reload the list every time */
    }
    d->cur = (d->cur + 1) % d->n;
    d->enter_at = now;
    cb->enter(cb->ctx, d->cur);
    cb->changed(cb->ctx);
    return idle ? SVC_DIAL_IDLE : SVC_DIAL_MODE;
}

bool svc_dial_pick(svc_dial_t *d, const svc_dial_cb_t *cb, int idx, uint64_t now)
{
    if (!d->cand_pending) {
        return false;
    }
    d->cand = idx;
    d->cancel_at = now + d->flush_ms[d->cur];
    cb->changed(cb->ctx);
    return true;
}

void svc_dial_cancel(svc_dial_t *d, const svc_dial_cb_t *cb, uint64_t now)
{
    d->cand = -1;
    d->cand_pending = false;
    d->shown_at = now;   /* a press made before this meant the candidate, not what the knob does without one */
    cb->changed(cb->ctx);
}

svc_dial_rel_t svc_dial_relation(const svc_mode_t *acting, const svc_mode_t *other, bool committed)
{
    if (acting->browse == SVC_BROWSE_NONE || other->browse == SVC_BROWSE_NONE) {
        return SVC_REL_NONE;
    }
    if (committed) {
        return SVC_REL_CANCEL;
    }
    if (acting->browse == SVC_BROWSE_CHILD) {
        return other->browse == SVC_BROWSE_PARENT ? SVC_REL_TOUCH : SVC_REL_CANCEL;   /* two children share one list */
    }
    return SVC_REL_CANCEL;   /* one parent at a time decides the list */
}

void svc_dial_touch(svc_dial_t *d, uint64_t now)
{
    if (d->cand_pending) {
        d->cancel_at = now + d->flush_ms[d->cur];
    }
}

void svc_dial_shown(svc_dial_t *d, uint64_t now)
{
    if (d->prep_ran) {
        d->enter_at = now;
        d->shown_at = now;   /* also when it failed: a press made while it was loading means nothing */
        d->prep_ran = false;
    }
    if (d->cand_pending) {
        d->shown_at = now;
        svc_dial_touch(d, now);
    }
}

bool svc_dial_press_blind(const svc_dial_t *d, uint64_t at)
{
    return at < d->shown_at;
}

void svc_dial_tick(svc_dial_t *d, const svc_dial_cb_t *cb, uint64_t now)
{
    if (d->kind[d->cur] == SVC_MODE_DELTA) {
        if (d->acc != 0 && due(now, d->last_flush + d->flush_ms[d->cur])) {
            dial_flush(d, cb, now);
        }
    } else if (d->cand_pending && due(now, d->cancel_at)) {   /* only looked at: nothing was chosen */
        svc_dial_cancel(d, cb, now);
    }
}

int svc_dial_wait_ms(const svc_dial_t *d, uint64_t now)
{
    uint64_t at;
    if (d->kind[d->cur] == SVC_MODE_DELTA) {
        if (d->acc == 0) {
            return -1;
        }
        at = d->last_flush + d->flush_ms[d->cur];
    } else if (d->cand_pending) {
        at = d->cancel_at;
    } else {
        return -1;
    }
    if (at <= now) {
        return 0;
    }
    uint64_t w = at - now;
    return w > INT32_MAX ? INT32_MAX : (int)w;
}

/* ---------------------------------------------------------------- dial input queue */

static svc_inq_evt_t *inq_at(svc_inq_t *q, int i)
{
    return &q->e[(q->head + i) % SVC_INQ_LEN];
}

bool svc_inq_push(svc_inq_t *q, int page, int knob, bool press, int delta, uint64_t now, uint32_t gen)
{
    if (q->n > 0) {   /* only the queue TAIL: merging with an older entry would reorder the input around the events in between */
        svc_inq_evt_t *e = inq_at(q, q->n - 1);
        if (e->knob == knob && e->page == page) {
            if (!press && !e->press) {
                long v = (long)e->delta + delta;
                e->delta = v > SVC_INQ_ROT_MAX ? SVC_INQ_ROT_MAX : (v < -SVC_INQ_ROT_MAX ? -SVC_INQ_ROT_MAX : (int)v);
                e->at = now;
                return true;
            }
            if (press && e->press && !e->pick && e->n_press < UINT8_MAX && e->gen == gen && !due(now, e->at + SVC_INQ_PRESS_MERGE_MS)) {
                e->n_press++;   /* its age stays right for each of them: how old a press is decides whether it still counts */
                return true;
            }
        }
    }
    if (q->n >= SVC_INQ_LEN) {
        return false;
    }
    *inq_at(q, q->n) = (svc_inq_evt_t){ .page = (int8_t)page, .knob = (int8_t)knob, .press = press, .n_press = press ? 1 : 0,
                                        .delta = press ? 0 : delta, .at = now, .gen = gen };
    q->n++;
    return true;
}

bool svc_inq_push_pick(svc_inq_t *q, int page, int knob, int idx, uint32_t id, uint64_t now, uint32_t gen)
{
    if (q->n >= SVC_INQ_LEN) {
        return false;
    }
    *inq_at(q, q->n) = (svc_inq_evt_t){ .page = (int8_t)page, .knob = (int8_t)knob, .press = true, .n_press = 1, .at = now, .gen = gen,
                                        .pick = true, .pick_idx = idx, .pick_id = id };
    q->n++;
    return true;
}

bool svc_inq_pop(svc_inq_t *q, svc_inq_evt_t *out)
{
    if (q->n <= 0) {
        return false;
    }
    *out = *inq_at(q, 0);
    q->head = (q->head + 1) % SVC_INQ_LEN;
    q->n--;
    return true;
}

bool svc_inq_action_late(const svc_inq_evt_t *e, uint64_t now)
{
    return due(now, e->at + SVC_INQ_ACTION_MAX_AGE_MS);
}

bool svc_inq_press_stale(const svc_inq_evt_t *e, const svc_dial_t *d, uint32_t gen)
{
    return !d->cand_pending && e->gen != gen;
}

int svc_inq_drop_presses(svc_inq_t *q, int page, int knob)
{
    int kept = 0, dropped = 0;
    bool turned = false;
    for (int i = 0; i < q->n; i++) {
        svc_inq_evt_t e = *inq_at(q, i);
        bool mine = e.page == page && e.knob == knob;
        if (mine && !e.press) {
            turned = true;
        }
        if (mine && e.press && !turned) {
            dropped += e.n_press;
        } else {
            *inq_at(q, kept++) = e;
        }
    }
    q->n = kept;
    return dropped;
}

/* ---------------------------------------------------------------- candidates on keys */

int svc_cand_slot(int slot, int slots, int cand, int count)
{
    if (slot < 0 || slot >= slots || cand < 0 || cand >= count) {
        return -1;
    }
    const int before = slots >= 3 ? 1 : 0;   /* the keys before the highlighted one */
    const int d = slot - before;
    /* the next entry comes first, then the previous one, then what follows: a short list leaves the last keys alone */
    const int need = d == 0 ? 1 : d == 1 ? 2 : d < 0 ? 3 : d + 1 + before;
    return count < need ? -1 : (cand + d + count) % count;
}

uint32_t svc_cand_id(const svc_item_t *it)
{
    uint32_t h = 2166136261u;
    for (const char *s = it->id; *s; s++) {
        h = (h ^ (uint8_t)*s) * 16777619u;
    }
    return h ? h : 1;
}

void svc_keycand_drawn(svc_keycand_t *k, int page, int knob, int idx, uint32_t id, uint64_t now)
{
    if (id) {
        *k = (svc_keycand_t){ page, knob, idx, id, 0 };
    } else if (k->id) {
        k->id = 0;
        k->guard_until = now + SVC_CAND_GUARD_MS;
    }
}

svc_touch_t svc_keycand_touch(const svc_keycand_t *k, int page, uint64_t now)
{
    if (k->id) {
        return k->page == page ? SVC_TOUCH_PICK : SVC_TOUCH_IGNORE;   /* the page changed, but the key does not show it yet */
    }
    return k->page == page && !due(now, k->guard_until) ? SVC_TOUCH_IGNORE : SVC_TOUCH_OWN;
}

/* ---------------------------------------------------------------- PKCE / OAuth */

int svc_b64url(const uint8_t *in, size_t n, char *out, size_t cap)
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t need = (n / 3) * 4 + (n % 3 == 0 ? 0 : (n % 3) + 1);
    if (!out || cap < need + 1) {
        return -1;
    }
    size_t o = 0;
    size_t i = 0;
    for (; i + 3 <= n; i += 3) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        out[o++] = T[(v >> 18) & 63];
        out[o++] = T[(v >> 12) & 63];
        out[o++] = T[(v >> 6) & 63];
        out[o++] = T[v & 63];
    }
    if (n - i == 1) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = T[(v >> 18) & 63];
        out[o++] = T[(v >> 12) & 63];
    } else if (n - i == 2) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
        out[o++] = T[(v >> 18) & 63];
        out[o++] = T[(v >> 12) & 63];
        out[o++] = T[(v >> 6) & 63];
    }
    out[o] = 0;
    return (int)o;
}

bool svc_verifier_valid(const char *v)
{
    if (!v) {
        return false;
    }
    size_t n = strlen(v);
    if (n < 43 || n > 128) {
        return false;
    }
    for (; *v; v++) {
        char c = *v;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '.' ||
              c == '_' || c == '~')) {
            return false;
        }
    }
    return true;
}

bool svc_client_id_valid(const char *id)
{
    if (!id) {
        return false;
    }
    size_t n = strlen(id);
    if (n < 8 || n > SVC_CLIENT_ID_MAX) {
        return false;
    }
    for (; *id; id++) {
        char c = *id;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
            return false;
        }
    }
    return true;
}

int svc_urlencode(const char *in, char *out, size_t cap)
{
    static const char HEX[] = "0123456789ABCDEF";
    size_t o = 0;
    if (!in || !out || cap == 0) {
        return -1;
    }
    for (; *in; in++) {
        unsigned char c = (unsigned char)*in;
        bool keep = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '.' ||
                    c == '_' || c == '~';
        if (o + (keep ? 1 : 3) + 1 > cap) {
            return -1;
        }
        if (keep) {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = HEX[c >> 4];
            out[o++] = HEX[c & 15];
        }
    }
    out[o] = 0;
    return (int)o;
}

/* Appends "&key=urlencode(value)" ('&' omitted for the first pair). false when out is full. */
static bool append_kv(char *out, size_t cap, size_t *len, const char *key, const char *value)
{
    size_t kl = strlen(key);
    size_t need = *len + (*len ? 1 : 0) + kl + 1;
    if (need + 1 > cap) {
        return false;
    }
    if (*len) {
        out[(*len)++] = '&';
    }
    memcpy(out + *len, key, kl);
    *len += kl;
    out[(*len)++] = '=';
    int n = svc_urlencode(value, out + *len, cap - *len);
    if (n < 0) {
        return false;
    }
    *len += (size_t)n;
    return true;
}

int svc_build_authorize_url(const svc_oauth_t *o, const char *client_id, const char *challenge, const char *state,
                            char *out, size_t cap)
{
    if (!o || !o->authorize_url || !client_id || !challenge || !state || !out) {
        return -1;
    }
    size_t bl = strlen(o->authorize_url) + 1;   /* + '?' */
    if (cap <= bl) {
        return -1;
    }
    memcpy(out, o->authorize_url, bl - 1);
    out[bl - 1] = '?';
    size_t len = 0;
    char *q = out + bl;
    size_t qcap = cap - bl;
    if (!append_kv(q, qcap, &len, "client_id", client_id) || !append_kv(q, qcap, &len, "response_type", "code") ||
        !append_kv(q, qcap, &len, "redirect_uri", o->redirect_uri) ||
        !append_kv(q, qcap, &len, "code_challenge_method", "S256") ||
        !append_kv(q, qcap, &len, "code_challenge", challenge) || !append_kv(q, qcap, &len, "state", state) ||
        !append_kv(q, qcap, &len, "scope", o->scopes ? o->scopes : "")) {
        return -1;
    }
    return (int)(bl + len);
}

int svc_build_token_form_code(const svc_oauth_t *o, const char *client_id, const char *code, const char *verifier, char *out, size_t cap)
{
    size_t len = 0;
    if (!o || !client_id || !code || !verifier || !out || cap == 0) {
        return -1;
    }
    if (!append_kv(out, cap, &len, "grant_type", "authorization_code") || !append_kv(out, cap, &len, "code", code) ||
        !append_kv(out, cap, &len, "redirect_uri", o->redirect_uri) ||
        !append_kv(out, cap, &len, "client_id", client_id) || !append_kv(out, cap, &len, "code_verifier", verifier)) {
        return -1;
    }
    return (int)len;
}

int svc_build_token_form_refresh(const char *client_id, const char *refresh_token, char *out, size_t cap)
{
    size_t len = 0;
    if (!client_id || !refresh_token || !out || cap == 0) {
        return -1;
    }
    if (!append_kv(out, cap, &len, "grant_type", "refresh_token") ||
        !append_kv(out, cap, &len, "refresh_token", refresh_token) || !append_kv(out, cap, &len, "client_id", client_id)) {
        return -1;
    }
    return (int)len;
}

static int hexval(char c)
{
    return (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
}

/* Decode s[0..n) (query component: '+' = space) into out. false if it does not fit or has a bad escape. */
static bool pct_decode(const char *s, size_t n, char *out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '%') {
            if (i + 2 >= n) {
                return false;
            }
            int a = hexval(s[i + 1]), b = hexval(s[i + 2]);
            if (a < 0 || b < 0) {
                return false;
            }
            if (a == 0 && b == 0) {   /* a decoded NUL would silently truncate the C string */
                return false;
            }
            c = (char)((a << 4) | b);
            i += 2;
        } else if (c == '+') {
            c = ' ';
        }
        if (o + 1 >= cap) {
            return false;
        }
        out[o++] = c;
    }
    if (cap == 0) {
        return false;
    }
    out[o] = 0;
    return true;
}

bool svc_parse_redirect_input(const char *in, const char *expected_state, char *code, size_t code_cap,
                                  char *err, size_t err_len)
{
    if (code && code_cap) {
        code[0] = 0;
    }
    if (!in || !code || code_cap == 0) {
        SET_ERR("入力がありません");
        return false;
    }
    while (*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n') {
        in++;
    }
    size_t len = strlen(in);
    while (len && (in[len - 1] == ' ' || in[len - 1] == '\t' || in[len - 1] == '\r' || in[len - 1] == '\n')) {
        len--;
    }
    if (len == 0) {
        SET_ERR("URL またはコードを貼り付けてください");
        return false;
    }
    if (len > SVC_INPUT_MAX) {
        SET_ERR("入力が長すぎます");
        return false;
    }
    const char *q = NULL;      /* query string start */
    size_t qlen = 0;
    const char *qm = memchr(in, '?', len);
    if (qm) {
        q = qm + 1;
        qlen = len - (size_t)(q - in);
    } else if (memchr(in, '=', len)) {
        q = in;                /* "code=..&state=.." pasted without the URL part */
        qlen = len;
    }
    if (!q) {                  /* the bare authorization code */
        for (size_t i = 0; i < len; i++) {
            char c = in[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_' ||
                  c == '.' || c == '~')) {
                SET_ERR("貼り付けた内容がURLでもコードでもありません");
                return false;
            }
        }
        if (len + 1 > code_cap) {
            SET_ERR("コードが長すぎます");
            return false;
        }
        memcpy(code, in, len);
        code[len] = 0;
        return true;
    }
    const char *hash = memchr(q, '#', qlen);
    if (hash) {
        qlen = (size_t)(hash - q);
    }
    char state[96] = "", errp[64] = "";
    bool have_code = false, have_state = false;
    size_t i = 0;
    while (i < qlen) {
        size_t e = i;
        while (e < qlen && q[e] != '&') {
            e++;
        }
        const char *eq = memchr(q + i, '=', e - i);
        if (eq) {
            size_t kl = (size_t)(eq - (q + i));
            const char *v = eq + 1;
            size_t vl = e - i - kl - 1;
            if (kl == 4 && !strncmp(q + i, "code", 4)) {
                if (!pct_decode(v, vl, code, code_cap)) {
                    SET_ERR("code が不正です");
                    code[0] = 0;
                    return false;
                }
                have_code = code[0] != 0;
            } else if (kl == 5 && !strncmp(q + i, "state", 5)) {
                if (!pct_decode(v, vl, state, sizeof(state))) {
                    SET_ERR("state が不正です");
                    code[0] = 0;
                    return false;
                }
                have_state = true;
            } else if (kl == 5 && !strncmp(q + i, "error", 5)) {
                if (!pct_decode(v, vl, errp, sizeof(errp))) {
                    strcpy(errp, "?");
                }
            }
        }
        i = e + 1;
    }
    if (errp[0]) {
        SET_ERR("認可が拒否されました (error=%s)。最初からやり直してください", errp);
        code[0] = 0;
        return false;
    }
    if (!have_code) {
        SET_ERR("URL に code= がありません");
        return false;
    }
    if (!have_state || !expected_state || strcmp(state, expected_state) != 0) {   /* URL / query form: state is mandatory */
        SET_ERR(have_state ? "state が一致しません。「認可を開始」からやり直してください"
                    : "URL に state= がありません。リダイレクト後の URL 全体を貼り付けてください");
        code[0] = 0;
        return false;
    }
    return true;
}


bool svc_parse_token(const char *json, char *access, size_t access_cap, char *refresh, size_t refresh_cap,
                         int *expires_in)
{
    if (access && access_cap) {
        access[0] = 0;
    }
    if (refresh && refresh_cap) {
        refresh[0] = 0;
    }
    if (expires_in) {
        *expires_in = 3600;
    }
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }
    const char *at = str_of(root, "access_token");
    const char *rt = str_of(root, "refresh_token");
    bool ok = at && at[0] && strlen(at) < access_cap;
    if (ok) {
        strcpy(access, at);
        if (rt && rt[0] && refresh && refresh_cap) {
            if (strlen(rt) >= refresh_cap) {   /* present but not storable: not the same as "not rotated" */
                ok = false;
            } else {
                strcpy(refresh, rt);
            }
        }
        const cJSON *ex = cJSON_GetObjectItem(root, "expires_in");
        if (expires_in && cJSON_IsNumber(ex) && ex->valuedouble >= 1 && ex->valuedouble <= 86400) {
            *expires_in = (int)ex->valuedouble;
        }
    }
    cJSON_Delete(root);
    return ok;
}

void svc_parse_api_error(const char *json, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return;
    }
    out[0] = 0;
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (cJSON_IsObject(root)) {
        const cJSON *e = cJSON_GetObjectItem(root, "error");
        const char *s = NULL;
        if (cJSON_IsObject(e)) {
            s = str_of(e, "reason");
            if (!s || !s[0]) {
                s = str_of(e, "message");
            }
        } else if (cJSON_IsString(e)) {
            s = str_of(root, "error_description");
            if (!s || !s[0]) {
                s = e->valuestring;
            }
        }
        if (s) {
            svc_utf8_copy(out, cap, s);
        }
    }
    cJSON_Delete(root);
}

int svc_time_left_ms(int64_t start_us, int64_t now_us, int total_ms, int per_op_ms)
{
    int64_t left = (int64_t)total_ms - (now_us - start_us) / 1000;
    if (left <= 0 || per_op_ms <= 0) {
        return 0;
    }
    return left < per_op_ms ? (int)left : per_op_ms;
}

bool svc_fin_may_commit(svc_fin_state_t st, uint32_t cur_id, uint32_t id, int64_t now_us, int64_t deadline_us)
{
    return st == SVC_FIN_WAITING && cur_id == id && !(deadline_us && now_us > deadline_us);
}

svc_fin_res_t svc_fin_resolve(svc_fin_state_t st, uint32_t cur_id, uint32_t id)
{
    if (cur_id != id) {
        return SVC_FIN_RES_SUPERSEDED;
    }
    return st == SVC_FIN_DONE ? SVC_FIN_RES_RESULT : SVC_FIN_RES_ABANDON;
}

int svc_body_tail(int extra_read_result)
{
    return extra_read_result < 0 ? -1 : (extra_read_result > 0 ? 1 : 0);
}

int svc_parse_retry_after(const char *v)
{
    if (!v) {
        return -1;
    }
    while (*v == ' ' || *v == '\t') {
        v++;
    }
    if (!isdigit((unsigned char)*v)) {
        return -1;
    }
    long n = 0;
    while (isdigit((unsigned char)*v)) {
        n = n * 10 + (*v++ - '0');
        if (n > 86400) {
            return -1;
        }
    }
    while (*v == ' ' || *v == '\t') {
        v++;
    }
    return *v ? -1 : (int)n;
}

void svc_retry_after_text(int seconds, char *out, size_t cap)
{
    if (seconds < 0) {
        snprintf(out, cap, "待ち時間は不明");
    } else {
        snprintf(out, cap, "Retry-After %d 秒", seconds);
    }
}

bool svc_refresh_pack(const char *client_id, const char *token, char *out, size_t cap)
{
    if (!client_id || !client_id[0] || !token || !token[0]) {
        return false;
    }
    int n = snprintf(out, cap, "1:%s:%s", client_id, token);
    return n > 0 && (size_t)n < cap;
}

bool svc_secrets_check(const svc_secrets_t *v, char *err, size_t err_len)
{
#define SECRETS_ERR(msg) do { if (err && err_len) { snprintf(err, err_len, "%s", msg); } return false; } while (0)
    if (!v || memchr(v->client_id, 0, sizeof(v->client_id)) == NULL || memchr(v->refresh_token, 0, sizeof(v->refresh_token)) == NULL) {
        SECRETS_ERR("認証情報の形式が不正です");
    }
    if (v->client_id[0] && !svc_client_id_valid(v->client_id)) {
        SECRETS_ERR("Client ID は英数字 8〜64 文字です");
    }
    size_t n = strlen(v->refresh_token);
    if (n == 0) {
        return true;
    }
    if (!v->client_id[0]) {
        SECRETS_ERR("Client ID が無いのに refresh token があります");
    }
    if (n > SVC_REFRESH_MAX) {
        SECRETS_ERR("refresh token が長すぎます");
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)v->refresh_token[i];
        if (c < 0x21 || c > 0x7e) {
            SECRETS_ERR("refresh token に使えない文字があります");
        }
    }
    return true;
#undef SECRETS_ERR
}

bool svc_refresh_unpack(const char *rec, const char *client_id, char *out, size_t cap)
{
    if (out && cap) {
        out[0] = 0;
    }
    if (!rec || !client_id || !client_id[0] || !out || !cap) {
        return false;
    }
    size_t cl = strlen(client_id);
    if (strncmp(rec, "1:", 2) != 0 || strncmp(rec + 2, client_id, cl) != 0 || rec[2 + cl] != ':' || !rec[3 + cl] ||
        strlen(rec + 3 + cl) >= cap) {
        return false;   /* old format / refresh token issued for another client id */
    }
    strcpy(out, rec + 3 + cl);
    return true;
}
