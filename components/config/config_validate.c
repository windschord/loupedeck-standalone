/*
 * Pure (no ESP-IDF, no flash, no FreeRTOS) part of the configuration: parsers, name rules, schema
 * validation and the JSON nesting guard. Kept separate from config.c so it builds and is unit tested on the
 * host (components/config/test).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "config.h"

static config_action_validator_t s_validator;

#define SET_ERR(...) do { if (err && err_len) snprintf(err, err_len, __VA_ARGS__); } while (0)


void config_set_action_validator(config_action_validator_t fn)
{
    s_validator = fn;
}

/* ---------------------------------------------------------------- helpers */

bool config_parse_color(const char *s, uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (!s || s[0] != '#' || strlen(s) != 7) {
        return false;
    }
    for (int i = 1; i < 7; i++) {
        if (!isxdigit((unsigned char)s[i])) {
            return false;
        }
    }
    unsigned long v = strtoul(s + 1, NULL, 16);
    *r = (v >> 16) & 0xff;
    *g = (v >> 8) & 0xff;
    *b = v & 0xff;
    return true;
}

bool config_icon_name_valid(const char *name)
{
    if (!name) {
        return false;
    }
    size_t n = strlen(name);
    static const char ext[] = ".rgb565";
    if (n <= sizeof(ext) - 1 || n > 32 + sizeof(ext) - 1 || strcmp(name + n - (sizeof(ext) - 1), ext) != 0) {
        return false;
    }
    for (size_t i = 0; i < n - (sizeof(ext) - 1); i++) {
        char c = name[i];
        if (!(isalnum((unsigned char)c) || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool config_label_size_parse(const char *s, uint8_t *out)
{
    static const char *const names[] = { "small", "medium", "large" };
    for (uint8_t i = 0; i < 3; i++) {
        if (s && strcmp(s, names[i]) == 0) {
            *out = i;
            return true;
        }
    }
    return false;
}

bool config_label_pos_parse(const char *s, uint8_t *out)
{
    static const char *const names[] = { "top", "center", "bottom" };
    for (uint8_t i = 0; i < 3; i++) {
        if (s && strcmp(s, names[i]) == 0) {
            *out = i;
            return true;
        }
    }
    return false;
}

static esp_err_t validate_action_opt(const cJSON *a, const char *what, char *err, size_t err_len)
{
    if (!a) {
        return ESP_OK;
    }
    if (!cJSON_IsObject(a)) {
        SET_ERR("%s: action must be an object", what);
        return ESP_ERR_INVALID_ARG;
    }
    if (s_validator) {
        char sub[96] = "";
        if (s_validator(a, sub, sizeof(sub)) != ESP_OK) {
            SET_ERR("%s: %s", what, sub);
            return ESP_ERR_INVALID_ARG;
        }
    }
    return ESP_OK;
}

static bool int_in(const cJSON *n, int lo, int hi, int *out)
{
    if (!cJSON_IsNumber(n) || n->valuedouble < lo || n->valuedouble > hi) {
        return false;
    }
    *out = (int)n->valuedouble;
    return true;
}

/* REQ-0005: validate config.json before saving or loading */
esp_err_t config_validate(const cJSON *root, char *err, size_t err_len)
{
    if (!cJSON_IsObject(root)) {
        SET_ERR("root must be an object");
        return ESP_ERR_INVALID_ARG;
    }
    int tmp;
    const cJSON *br = cJSON_GetObjectItem(root, "brightness");
    if (br && !int_in(br, 0, 10, &tmp)) {
        SET_ERR("brightness must be 0..10");
        return ESP_ERR_INVALID_ARG;
    }
    const cJSON *hi = cJSON_GetObjectItem(root, "history");
    if (hi && !int_in(hi, 0, CONFIG_HISTORY_MAX, &tmp)) {
        SET_ERR("history must be 0..%d", CONFIG_HISTORY_MAX);
        return ESP_ERR_INVALID_ARG;
    }
    const cJSON *mq = cJSON_GetObjectItem(root, "mqtt");
    if (mq) {
        const cJSON *uri = cJSON_GetObjectItem(mq, "uri");
        if (!cJSON_IsObject(mq) || (uri && !cJSON_IsString(uri))) {
            SET_ERR("mqtt must be {uri: string}");
            return ESP_ERR_INVALID_ARG;
        }
    }
    const cJSON *pages = cJSON_GetObjectItem(root, "pages");
    if (!cJSON_IsArray(pages) || cJSON_GetArraySize(pages) < 1 || cJSON_GetArraySize(pages) > CONFIG_MAX_PAGES) {
        SET_ERR("pages must be an array of 1..%d", CONFIG_MAX_PAGES);
        return ESP_ERR_INVALID_ARG;
    }
    const cJSON *ap = cJSON_GetObjectItem(root, "active_page");
    if (ap && !int_in(ap, 0, cJSON_GetArraySize(pages) - 1, &tmp)) {
        SET_ERR("active_page out of range");
        return ESP_ERR_INVALID_ARG;
    }
    int pi = 0;
    const cJSON *page;
    cJSON_ArrayForEach(page, pages) {
        char what[48];
        const cJSON *name = cJSON_GetObjectItem(page, "name");
        if (!cJSON_IsObject(page) || !cJSON_IsString(name) || strlen(name->valuestring) > 31) {
            SET_ERR("pages[%d]: name (string <=31) required", pi);
            return ESP_ERR_INVALID_ARG;
        }
        uint32_t seen = 0;
        const cJSON *keys = cJSON_GetObjectItem(page, "keys");
        if (keys && !cJSON_IsArray(keys)) {
            SET_ERR("pages[%d].keys must be an array", pi);
            return ESP_ERR_INVALID_ARG;
        }
        const cJSON *k;
        cJSON_ArrayForEach(k, keys) {
            int idx;
            uint8_t r, g, b;
            snprintf(what, sizeof(what), "pages[%d].keys", pi);
            if (!int_in(cJSON_GetObjectItem(k, "index"), 0, CONFIG_MAX_KEY_INDEX, &idx) || (seen & (1u << idx))) {
                SET_ERR("%s: bad or duplicate index", what);
                return ESP_ERR_INVALID_ARG;
            }
            seen |= 1u << idx;
            const cJSON *bg = cJSON_GetObjectItem(k, "bg");
            const cJSON *icon = cJSON_GetObjectItem(k, "icon");
            const cJSON *label = cJSON_GetObjectItem(k, "label");
            const cJSON *lcol = cJSON_GetObjectItem(k, "label_color");
            const cJSON *lsize = cJSON_GetObjectItem(k, "label_size");
            const cJSON *lpos = cJSON_GetObjectItem(k, "label_pos");
            uint8_t tmp;
            if ((lcol && (!cJSON_IsString(lcol) || !config_parse_color(lcol->valuestring, &r, &g, &b))) ||
                (lsize && (!cJSON_IsString(lsize) || !config_label_size_parse(lsize->valuestring, &tmp))) ||
                (lpos && (!cJSON_IsString(lpos) || !config_label_pos_parse(lpos->valuestring, &tmp)))) {
                SET_ERR("%s[index %d]: bad label_color (#RRGGBB) / label_size (small|medium|large) / label_pos (top|center|bottom)", what, idx);
                return ESP_ERR_INVALID_ARG;
            }
            if ((bg && (!cJSON_IsString(bg) || !config_parse_color(bg->valuestring, &r, &g, &b))) ||
                (icon && (!cJSON_IsString(icon) || (icon->valuestring[0] && !config_icon_name_valid(icon->valuestring)))) ||
                (label && (!cJSON_IsString(label) || strlen(label->valuestring) > 47))) {
                SET_ERR("%s[index %d]: bad bg/icon/label", what, idx);
                return ESP_ERR_INVALID_ARG;
            }
            if (validate_action_opt(cJSON_GetObjectItem(k, "action"), what, err, err_len) != ESP_OK) {
                return ESP_ERR_INVALID_ARG;
            }
        }
        seen = 0;
        const cJSON *knobs = cJSON_GetObjectItem(page, "knobs");
        if (knobs && !cJSON_IsArray(knobs)) {
            SET_ERR("pages[%d].knobs must be an array", pi);
            return ESP_ERR_INVALID_ARG;
        }
        cJSON_ArrayForEach(k, knobs) {
            int idx;
            snprintf(what, sizeof(what), "pages[%d].knobs", pi);
            if (!int_in(cJSON_GetObjectItem(k, "index"), 0, 6, &idx) || (seen & (1u << idx))) {
                SET_ERR("%s: bad or duplicate index", what);
                return ESP_ERR_INVALID_ARG;
            }
            seen |= 1u << idx;
            static const char *const acts[] = { "cw", "ccw", "press" };
            for (size_t i = 0; i < 3; i++) {
                if (validate_action_opt(cJSON_GetObjectItem(k, acts[i]), what, err, err_len) != ESP_OK) {
                    return ESP_ERR_INVALID_ARG;
                }
            }
        }
        seen = 0;
        const cJSON *btns = cJSON_GetObjectItem(page, "buttons");
        if (btns && !cJSON_IsArray(btns)) {
            SET_ERR("pages[%d].buttons must be an array", pi);
            return ESP_ERR_INVALID_ARG;
        }
        cJSON_ArrayForEach(k, btns) {
            int idx;
            uint8_t r, g, b;
            snprintf(what, sizeof(what), "pages[%d].buttons", pi);
            const cJSON *col = cJSON_GetObjectItem(k, "color");
            if (!int_in(cJSON_GetObjectItem(k, "index"), 0, 7, &idx) || (seen & (1u << idx)) ||
                (col && (!cJSON_IsString(col) || !config_parse_color(col->valuestring, &r, &g, &b)))) {
                SET_ERR("%s: bad index/color", what);
                return ESP_ERR_INVALID_ARG;
            }
            seen |= 1u << idx;
            if (validate_action_opt(cJSON_GetObjectItem(k, "action"), what, err, err_len) != ESP_OK) {
                return ESP_ERR_INVALID_ARG;
            }
        }
        pi++;
    }
    return ESP_OK;
}

/* ---------------------------------------------------------------- JSON nesting guard */

/* REQ-0011: limit on JSON bracket nesting */
bool config_json_depth_ok(const char *s, size_t len, int max_depth)
{
    if (!s) {
        return false;
    }
    int depth = 0;
    bool in_str = false;
    for (size_t i = 0; i < len && s[i]; i++) {
        char c = s[i];
        if (in_str) {
            if (c == '\\') {
                i++; /* skip the escaped character (\" must not end the string) */
            } else if (c == '"') {
                in_str = false;
            }
            continue;
        }
        if (c == '"') {
            in_str = true;
        } else if (c == '[' || c == '{') {
            if (++depth > max_depth) {
                return false;
            }
        } else if ((c == ']' || c == '}') && depth > 0) {
            depth--;
        }
    }
    return true;
}

cJSON *config_json_parse_limited(const char *text, char *err, size_t err_len)
{
    if (!text) {
        SET_ERR("empty body");
        return NULL;
    }
    if (!config_json_depth_ok(text, strlen(text), CONFIG_JSON_MAX_DEPTH)) {
        SET_ERR("JSON nesting too deep (max %d)", CONFIG_JSON_MAX_DEPTH);
        return NULL;
    }
    cJSON *j = cJSON_Parse(text);
    if (!j) {
        SET_ERR("JSON parse error");
    }
    return j;
}

/* ---- "saved_at" (REQ-0033). In the file and not taken from the file's date: an editor on a PC changes that one. ---- */

#define SAVED_AT "saved_at"

time_t config_saved_at_of(const cJSON *root)
{
    const cJSON *v = cJSON_GetObjectItem(root, SAVED_AT);
    /* 2020 to 2100, like the time that the browser sends */
    return cJSON_IsNumber(v) && v->valuedouble >= 1577836800.0 && v->valuedouble < 4102444800.0 ? (time_t)v->valuedouble : 0;
}

static void remove_saved_at(cJSON *j)
{
    while (cJSON_GetObjectItem(j, SAVED_AT)) {      /* a client can send it twice */
        cJSON_DeleteItemFromObject(j, SAVED_AT);
    }
}

bool config_stamp_saved(cJSON *j, const cJSON *old, time_t now)
{
    remove_saved_at(j);
    if (old) {
        cJSON *plain = cJSON_Duplicate(old, true);  /* without the key: somebody may have written it as "Saved_At" on a PC */
        if (plain) {
            remove_saved_at(plain);
        }
        const bool same = plain && cJSON_Compare(j, plain, true);
        cJSON_Delete(plain);
        if (same) {
            cJSON *was = cJSON_Duplicate(cJSON_GetObjectItem(old, SAVED_AT), true);
            if (was && !cJSON_AddItemToObject(j, SAVED_AT, was)) {
                cJSON_Delete(was);
            }
            return true;
        }
    }
    if (now > 0) {
        cJSON_AddNumberToObject(j, SAVED_AT, (double)now);
    }
    return false;
}
