#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script_data.h"

bool script_data_name_ok(const char *name)
{
    size_t n = strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-");
    return n > 0 && n <= SCRIPT_DATA_KEY_MAX && name[n] == 0;
}

/* The value in the line of `name`; NULL if there is none. *line, *next: the start of that line and of the following one. */
static const char *find(const script_data_t *d, const char *name, const char **line, const char **next)
{
    const size_t n = strlen(name);
    const char *end = d->lines + d->len;
    for (const char *p = d->lines; p < end; p = *next) {
        *line = p;
        *next = (const char *)memchr(p, '\n', (size_t)(end - p)) + 1;
        if (strncmp(p + 1, name, n) == 0 && p[n + 1] == '"') {
            return p + n + 3;       /* "name": */
        }
    }
    *line = *next = end;
    return NULL;
}

/* REQ-0032 */
script_data_result_t script_data_set(script_data_t *d, const char *name, const char *json)
{
    const char *line, *next;
    const char *old = find(d, name, &line, &next);
    if (old ? json && strlen(json) == (size_t)(next - old) - 1 && memcmp(old, json, strlen(json)) == 0 : !json) {
        return SCRIPT_DATA_SAME;
    }
    const size_t before = d->lines ? (size_t)(line - d->lines) : 0, after = d->len - (size_t)(next - line) - before;
    const size_t add = json ? strlen(name) + strlen(json) + 4 : 0;
    const size_t len = before + add + after;
    if (json && len > SCRIPT_DATA_MAX_BYTES) {
        return SCRIPT_DATA_FULL;
    }
    char *p = malloc(len + 1);
    if (!p) {
        return SCRIPT_DATA_NO_MEM;
    }
    if (before) {
        memcpy(p, d->lines, before);
    }
    if (json) {
        snprintf(p + before, add + 1, "\"%s\":%s\n", name, json);
    }
    if (after) {
        memcpy(p + before + add, next, after);
    }
    p[len] = 0;
    free(d->lines);
    d->lines = p;
    d->len = len;
    return SCRIPT_DATA_OK;
}

script_data_result_t script_data_get(const script_data_t *d, const char *name, char **json)
{
    const char *line, *next;
    const char *v = find(d, name, &line, &next);
    *json = v ? malloc((size_t)(next - v)) : NULL;
    if (*json) {
        memcpy(*json, v, (size_t)(next - v) - 1);
        (*json)[next - v - 1] = 0;
    }
    return v && !*json ? SCRIPT_DATA_NO_MEM : SCRIPT_DATA_OK;
}

char *script_data_text(const script_data_t *d)
{
    size_t lines = 0;
    for (size_t i = 0; i < d->len; i++) {
        lines += d->lines[i] == '\n';
    }
    char *out = malloc(d->len + lines + 5), *q = out;
    if (!out) {
        return NULL;
    }
    *q++ = '{';
    *q++ = '\n';
    for (size_t i = 0; i < d->len; i++) {
        if (d->lines[i] == '\n' && i + 1 < d->len) {
            *q++ = ',';
        }
        *q++ = d->lines[i];
    }
    strcpy(q, "}\n");
    return out;
}

script_data_result_t script_data_parse(script_data_t *d, const char *text)
{
    if (strncmp(text, "{\n", 2) != 0) {
        return SCRIPT_DATA_DAMAGED;
    }
    const char *p = text + 2;
    bool more = false;          /* the line before ended with a comma */
    script_data_result_t r = SCRIPT_DATA_OK;
    while (*p == '"') {
        const char *eol = strchr(p, '\n'), *quote = strchr(p + 1, '"');
        char name[SCRIPT_DATA_KEY_MAX + 1] = "";
        if (!eol || !quote || quote > eol || quote[1] != ':' || (size_t)(quote - p) > sizeof(name)) {
            break;
        }
        memcpy(name, p + 1, (size_t)(quote - p) - 1);
        const char *v = quote + 2, *end = eol;
        more = end > v && end[-1] == ',';
        end -= more;
        if (end <= v || !script_data_name_ok(name)) {
            break;
        }
        char *json = calloc(1, (size_t)(end - v) + 1);
        if (!json) {
            r = SCRIPT_DATA_NO_MEM;
            break;
        }
        memcpy(json, v, (size_t)(end - v));
        r = script_data_set(d, name, json);
        free(json);
        p = eol + 1;
        if (!more || r > SCRIPT_DATA_SAME) {
            break;
        }
    }
    if (r <= SCRIPT_DATA_SAME && !more && *p == '}' && p[1 + strspn(p + 1, "\r\n")] == 0) {
        return SCRIPT_DATA_OK;
    }
    script_data_free(d);
    return r == SCRIPT_DATA_NO_MEM ? r : SCRIPT_DATA_DAMAGED;
}

void script_data_free(script_data_t *d)
{
    free(d->lines);
    d->lines = NULL;
    d->len = 0;
}
