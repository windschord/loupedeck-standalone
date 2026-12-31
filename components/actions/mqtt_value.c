#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "mqtt_value.h"

#define NUMBER_MAX_LEN 32
#define JSON_MAX_DEPTH 8        /* cJSON recurses on the small stack of the MQTT task */

/* A plain decimal number, blanks around it allowed. strtod() alone would also take "nan", "inf", "0x10" and "21 °C". */
static bool parse_number(const char *s, size_t len, double *out)
{
    static const char blank[] = " \t\r\n";
    while (len && strchr(blank, s[0]) && s[0]) {
        s++;
        len--;
    }
    while (len && s[len - 1] && strchr(blank, s[len - 1])) {
        len--;
    }
    char b[NUMBER_MAX_LEN + 1];
    if (!len || len > NUMBER_MAX_LEN) {
        return false;
    }
    memcpy(b, s, len);
    b[len] = 0;
    if (strspn(b, "+-.0123456789eE") != len) {
        return false;
    }
    char *end;
    const double v = strtod(b, &end);
    if (end != b + len || !isfinite(v)) {
        return false;
    }
    *out = v;
    return true;
}

mqtt_value_kind_t mqtt_value_parse(const char *data, size_t len, const char *field, double *out)
{
    if (!field[0]) {
        return parse_number(data, len, out) ? MQTT_VALUE_NUMBER : MQTT_VALUE_NONE;
    }
    if (!len || memchr(data, 0, len) || !config_json_depth_ok(data, len, JSON_MAX_DEPTH)) {
        return MQTT_VALUE_NONE;
    }
    const char *end = data;
    cJSON *j = cJSON_ParseWithLengthOpts(data, len, &end, false);
    while (j && end < data + len && strchr(" \t\r\n", *end)) {
        end++;
    }
    mqtt_value_kind_t r = MQTT_VALUE_NONE;
    if (cJSON_IsObject(j) && end == data + len) {
        const cJSON *f = cJSON_GetObjectItemCaseSensitive(j, field);
        if (!f) {
            r = MQTT_VALUE_ABSENT;
        } else if (cJSON_IsNumber(f) && isfinite(f->valuedouble)) {
            *out = f->valuedouble;
            r = MQTT_VALUE_NUMBER;
        } else if (cJSON_IsString(f) && parse_number(f->valuestring, strlen(f->valuestring), out)) {
            r = MQTT_VALUE_NUMBER;
        }
    }
    cJSON_Delete(j);
    return r;
}

static mqtt_value_t *find(const mqtt_values_t *t, const char *topic, const char *field)
{
    for (size_t i = 0; i < t->n; i++) {
        if (!strcmp(t->v[i].topic, topic) && !strcmp(t->v[i].field, field)) {
            return &t->v[i];
        }
    }
    return NULL;
}

void mqtt_values_add(mqtt_values_t *t, const char *topic, const char *field)
{
    if (find(t, topic, field)) {
        return;
    }
    mqtt_value_t *v = &t->v[t->n++];
    memset(v, 0, sizeof(*v));
    snprintf(v->topic, sizeof(v->topic), "%s", topic);
    snprintf(v->field, sizeof(v->field), "%s", field);
}

void mqtt_values_keep(mqtt_values_t *t, mqtt_values_t *from)
{
    t->part = from->part;
    t->part_len = from->part_len;
    t->part_total = from->part_total;
    memcpy(t->part_topic, from->part_topic, sizeof(t->part_topic));
    from->part = NULL;
    for (size_t i = 0; i < t->n; i++) {
        const mqtt_value_t *old = find(from, t->v[i].topic, t->v[i].field);
        if (old) {
            t->v[i].asked = old->asked;
            t->v[i].known = old->known;
            t->v[i].value = old->value;
        }
    }
}

bool mqtt_values_has_topic(const mqtt_values_t *t, const char *topic)
{
    for (size_t i = 0; i < t->n; i++) {
        if (!strcmp(t->v[i].topic, topic)) {
            return true;
        }
    }
    return false;
}

bool mqtt_values_ask_next(mqtt_values_t *t, char topic[CONFIG_VALUE_TOPIC_LEN])
{
    size_t i = 0;
    while (i < t->n && t->v[i].asked) {
        i++;
    }
    if (i == t->n) {
        return false;
    }
    memcpy(topic, t->v[i].topic, CONFIG_VALUE_TOPIC_LEN);
    for (; i < t->n; i++) {
        t->v[i].asked = t->v[i].asked || !strcmp(t->v[i].topic, topic);
    }
    return true;
}

void mqtt_values_ask_all(mqtt_values_t *t)
{
    for (size_t i = 0; i < t->n; i++) {
        t->v[i].asked = false;
    }
}

static void drop_part(mqtt_values_t *t)
{
    free(t->part);
    t->part = NULL;
    t->part_len = t->part_total = 0;
}

/* data NULL = a message that cannot be a value */
static bool apply(mqtt_values_t *t, const char *topic, const char *data, size_t len)
{
    bool changed = false;
    for (size_t i = 0; i < t->n; i++) {
        mqtt_value_t *v = &t->v[i];
        double d = 0;
        if (strcmp(v->topic, topic)) {
            continue;
        }
        const mqtt_value_kind_t k = data ? mqtt_value_parse(data, len, v->field, &d) : MQTT_VALUE_NONE;
        if (k == MQTT_VALUE_ABSENT) {
            continue;
        }
        const bool known = k == MQTT_VALUE_NUMBER;
        changed = changed || known != v->known || (known && d != v->value);
        v->known = known;
        v->value = d;
    }
    return changed;
}

bool mqtt_values_feed(mqtt_values_t *t, const char *topic, size_t topic_len, const char *data, size_t len, size_t offset, size_t total)
{
    if (offset == 0) {
        drop_part(t);
        char name[CONFIG_VALUE_TOPIC_LEN];
        if (!topic || topic_len >= sizeof(name)) {
            return false;       /* no topic of ours is that long */
        }
        memcpy(name, topic, topic_len);
        name[topic_len] = 0;
        if (!mqtt_values_has_topic(t, name)) {
            return false;       /* the rest of a subscription that has ended */
        }
        if (len >= total) {
            return apply(t, name, data ? data : "", len);
        }
        if (total > MQTT_VALUE_MAX_LEN || !(t->part = malloc(total))) {
            return apply(t, name, NULL, 0);
        }
        memcpy(t->part_topic, name, sizeof(t->part_topic));
        t->part_total = total;
    }
    if (!t->part || offset != t->part_len || total != t->part_total || len > total - offset) {
        drop_part(t);
        return false;
    }
    if (len) {
        memcpy(t->part + offset, data, len);
        t->part_len += len;
    }
    if (t->part_len < total) {
        return false;
    }
    const bool changed = apply(t, t->part_topic, t->part, total);
    drop_part(t);
    return changed;
}

bool mqtt_values_forget(mqtt_values_t *t)
{
    bool had = false;
    drop_part(t);
    for (size_t i = 0; i < t->n; i++) {
        had = had || t->v[i].known;
        t->v[i].known = false;
    }
    return had;
}

bool mqtt_values_get(const mqtt_values_t *t, const char *topic, const char *field, double *out)
{
    const mqtt_value_t *v = find(t, topic, field);
    if (!v || !v->known) {
        return false;
    }
    *out = v->value;
    return true;
}

void mqtt_values_free(mqtt_values_t *t)
{
    drop_part(t);
    free(t->v);
    memset(t, 0, sizeof(*t));
}
