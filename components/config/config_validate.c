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

/* ---------------------------------------------------------------- page buttons (pure mapping to LED colours) */

static const uint8_t k_default_btn_color[CONFIG_BUTTON_COUNT][3] = {
    { 0xFF, 0xFF, 0xFF },   /* page 0: white  */
    { 0xFF, 0x00, 0x00 },   /* page 1: red    */
    { 0x00, 0xC8, 0x00 },   /* page 2: green  */
    { 0x00, 0x64, 0xFF },   /* page 3: blue   */
    { 0xFF, 0xC8, 0x00 },   /* page 4: yellow */
    { 0xC8, 0x00, 0xFF },   /* page 5: purple */
    { 0x00, 0xC8, 0xC8 },   /* page 6: cyan   */
    { 0xFF, 0x64, 0x00 },   /* page 7: orange */
};

bool config_default_button_color(int page_index, uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (page_index < 0 || page_index >= CONFIG_BUTTON_COUNT) {
        return false;
    }
    *r = k_default_btn_color[page_index][0];
    *g = k_default_btn_color[page_index][1];
    *b = k_default_btn_color[page_index][2];
    return true;
}

static uint8_t dim_channel(uint8_t c)
{
    uint8_t d = (uint8_t)(c * CONFIG_BUTTON_DIM_PERCENT / 100);
    uint8_t floor_v = c < CONFIG_BUTTON_DIM_MIN ? c : CONFIG_BUTTON_DIM_MIN;   /* a lit channel never vanishes */
    return d > floor_v ? d : floor_v;
}

void config_button_dim(uint8_t *r, uint8_t *g, uint8_t *b)
{
    *r = dim_channel(*r);
    *g = dim_channel(*g);
    *b = dim_channel(*b);
}

void config_page_button_leds(int page_count, int active_page, const config_rgb_opt_t page_color[CONFIG_BUTTON_COUNT],
                             const config_rgb_opt_t overlay[CONFIG_BUTTON_COUNT], uint8_t out[CONFIG_BUTTON_COUNT][3])
{
    for (int i = 0; i < CONFIG_BUTTON_COUNT; i++) {
        uint8_t r = 0, g = 0, b = 0;
        if (i < page_count) {
            if (page_color && page_color[i].has) {
                r = page_color[i].r;
                g = page_color[i].g;
                b = page_color[i].b;
            } else {
                config_default_button_color(i, &r, &g, &b);
            }
            if (i != active_page) {
                config_button_dim(&r, &g, &b);
            }
        }
        if (overlay && overlay[i].has) {   /* a script override wins over everything, also on a button without a page */
            r = overlay[i].r;
            g = overlay[i].g;
            b = overlay[i].b;
        }
        out[i][0] = r;
        out[i][1] = g;
        out[i][2] = b;
    }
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
        const cJSON *bcol = cJSON_GetObjectItem(page, "button_color");
        if (bcol) {
            uint8_t r, g, b;
            if (!cJSON_IsString(bcol) || !config_parse_color(bcol->valuestring, &r, &g, &b)) {
                SET_ERR("pages[%d].button_color must be \"#RRGGBB\"", pi);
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
        /* legacy: buttons[] is still accepted (backward compatible) but its action/colour are no longer used */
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
