#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config_state.h"

/* ---- printing: by hand, because it happens all the time, and a cJSON tree of all keys takes ~100 KB of small blocks in the
 * internal RAM (parsing does that once, at boot) ---- */

typedef struct {
    char *p;            /* NULL: out of memory */
    size_t len, cap;
} text_t;

static bool room(text_t *t, size_t more)
{
    if (t->p && t->len + more + 1 > t->cap) {
        size_t cap = (t->len + more + 1) * 2;
        char *p = realloc(t->p, cap);
        if (!p) {
            free(t->p);
        }
        t->p = p;
        t->cap = cap;
    }
    return t->p != NULL;
}

static void put(text_t *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void put(text_t *t, const char *fmt, ...)
{
    if (room(t, 64)) {      /* enough for every format used below */
        va_list ap;
        va_start(ap, fmt);
        t->len += (size_t)vsnprintf(t->p + t->len, t->cap - t->len, fmt, ap);
        va_end(ap);
    }
}

static void put_string(text_t *t, const char *s)
{
    put(t, "\"");
    for (; *s; s++) {
        if ((unsigned char)*s < 0x20 || *s == '"' || *s == '\\') {
            put(t, "\\u%04x", (unsigned char)*s);
        } else if (room(t, 1)) {
            t->p[t->len++] = *s;
        }
    }
    put(t, "\"");
}

/* REQ-0032 */
char *config_state_print(const config_state_t *s)
{
    text_t t = { .p = malloc(512), .cap = 512 };
    put(&t, "{\"page\":%d,\"script\":%lu", s->page, (unsigned long)s->script);
    if (s->brightness >= 0) {
        put(&t, ",\"brightness\":%d", s->brightness);
    }
    put(&t, ",\"buttons\":[");
    const char *sep = "";
    for (int i = 0; i < 8; i++) {
        if (s->btn_has[i]) {
            put(&t, "%s\n{\"index\":%d,\"color\":\"#%02X%02X%02X\"}", sep, i, s->btn_rgb[i][0], s->btn_rgb[i][1], s->btn_rgb[i][2]);
            sep = ",";
        }
    }
    put(&t, "],\"keys\":[");
    sep = "";
    for (int p = 0; s->keys && p < CONFIG_MAX_PAGES; p++) {
        for (int k = 0; k <= CONFIG_MAX_KEY_INDEX; k++) {
            const key_overlay_t *o = &s->keys[STATE_KEY(p, k)];
            if (!o->has_label && !o->has_bg) {
                continue;
            }
            put(&t, "%s\n{\"page\":%d,\"index\":%d", sep, p, k);
            sep = ",";
            if (o->has_bg) {
                put(&t, ",\"bg\":\"#%02X%02X%02X\"", o->r, o->g, o->b);
            }
            if (o->has_label) {
                put(&t, ",\"label\":");
                put_string(&t, o->label);
            }
            put(&t, "}");
        }
    }
    put(&t, "]}\n");
    return t.p;
}

/* ---- parsing ---- */

static bool get_int(const cJSON *o, const char *name, int max, int *out)
{
    const cJSON *v = cJSON_GetObjectItem(o, name);
    if (!cJSON_IsNumber(v) || !(v->valuedouble >= 0 && v->valuedouble <= max)) {
        return false;
    }
    *out = (int)v->valuedouble;
    return true;
}

static bool get_color(const cJSON *o, const char *name, uint8_t *r, uint8_t *g, uint8_t *b)
{
    const cJSON *v = cJSON_GetObjectItem(o, name);
    return cJSON_IsString(v) && config_parse_color(v->valuestring, r, g, b);
}

bool config_state_parse(const char *text, config_state_t *s)
{
    cJSON *j = config_json_parse_limited(text, NULL, 0);
    if (!cJSON_IsObject(j)) {
        cJSON_Delete(j);
        return false;
    }
    get_int(j, "page", CONFIG_MAX_PAGES - 1, &s->page);
    get_int(j, "brightness", 10, &s->brightness);
    const cJSON *script = cJSON_GetObjectItem(j, "script");
    if (cJSON_IsNumber(script) && script->valuedouble >= 0 && script->valuedouble <= UINT32_MAX) {
        s->script = (uint32_t)script->valuedouble;
    }
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(j, "buttons")) {
        int i;
        if (get_int(it, "index", 7, &i)) {
            s->btn_has[i] = get_color(it, "color", &s->btn_rgb[i][0], &s->btn_rgb[i][1], &s->btn_rgb[i][2]);
        }
    }
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(j, "keys")) {
        int p, k;
        if (!get_int(it, "page", CONFIG_MAX_PAGES - 1, &p) || !get_int(it, "index", CONFIG_MAX_KEY_INDEX, &k) ||
            (!s->keys && !(s->keys = calloc(STATE_KEY_COUNT, sizeof(*s->keys))))) {
            continue;
        }
        key_overlay_t *o = &s->keys[STATE_KEY(p, k)];
        o->has_bg = get_color(it, "bg", &o->r, &o->g, &o->b);
        const cJSON *label = cJSON_GetObjectItem(it, "label");
        if (cJSON_IsString(label)) {
            o->has_label = true;
            snprintf(o->label, sizeof(o->label), "%s", label->valuestring);
        }
    }
    cJSON_Delete(j);
    return true;
}
