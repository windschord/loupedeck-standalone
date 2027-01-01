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
#include "config_internal.h"

static config_action_validator_t s_validator;

#define SET_ERR(...) do { if (err && err_len) snprintf(err, err_len, __VA_ARGS__); } while (0)


void config_set_action_validator(config_action_validator_t fn)
{
    s_validator = fn;
}

/* ---------------------------------------------------------------- helpers */

static const char *value_problem(const cJSON *v);

static bool no_control(const char *s)
{
    for (; *s; s++) {
        if ((unsigned char)*s < 0x20 || *s == 0x7f) {
            return false;
        }
    }
    return true;
}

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

const char *config_icon_builtin(const char *icon)
{
    static const char prefix[] = "builtin:";
    if (!icon || strncmp(icon, prefix, sizeof(prefix) - 1) != 0) {
        return NULL;
    }
    const char *name = icon + sizeof(prefix) - 1;
    const size_t n = strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789-");
    return n >= 1 && n <= 32 && !name[n] ? name : NULL;
}

bool config_icon_ref_valid(const char *icon)
{
    return config_icon_name_valid(icon) || config_icon_builtin(icon);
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

bool config_bar_parse(const char *s, uint8_t *out)
{
    static const char *const names[] = { "none", "horizontal", "vertical" };
    for (uint8_t i = 0; i < 3; i++) {
        if (s && strcmp(s, names[i]) == 0) {
            *out = i;
            return true;
        }
    }
    return false;
}

bool config_repeat_parse(const char *s, bool *once)
{
    if (s && strcmp(s, "step") == 0) {
        *once = false;
        return true;
    }
    if (s && strcmp(s, "once") == 0) {
        *once = true;
        return true;
    }
    return false;
}

int config_knob_repeat_count(int delta, bool once)
{
    if (delta == 0) {
        return 0;
    }
    if (once) {
        return 1;
    }
    int n = delta < 0 ? -delta : delta;   /* delta is a small signed byte in practice; INT_MIN is clamped below anyway */
    return (n < 0 || n > CONFIG_KNOB_REPEAT_MAX) ? CONFIG_KNOB_REPEAT_MAX : n;
}

static esp_err_t validate_action_opt_ex(const cJSON *a, const char *what, bool dial, char *err, size_t err_len)
{
    if (!a) {
        return ESP_OK;
    }
    if (!cJSON_IsObject(a)) {
        SET_ERR("%s: action must be an object", what);
        return ESP_ERR_INVALID_ARG;
    }
    const cJSON *t = cJSON_GetObjectItem(a, "type");
    if (!dial && cJSON_IsString(t) && !strcmp(t->valuestring, "service_dial")) {   /* a dial config is no executable action */
        SET_ERR("%s: service_dial is only allowed as knobs[].dial", what);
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

static esp_err_t validate_action_opt(const cJSON *a, const char *what, char *err, size_t err_len)
{
    return validate_action_opt_ex(a, what, false, err, err_len);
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
    const cJSON *hp = cJSON_GetObjectItem(root, "haptic");
    if (hp) {
        const cJSON *en = cJSON_GetObjectItem(hp, "enabled");
        const cJSON *st = cJSON_GetObjectItem(hp, "strength");
        bool st_ok = !st || (cJSON_IsString(st) && (strcmp(st->valuestring, "short") == 0 ||
                                                    strcmp(st->valuestring, "medium") == 0 ||
                                                    strcmp(st->valuestring, "long") == 0));
        if (!cJSON_IsObject(hp) || (en && !cJSON_IsBool(en)) || !st_ok) {
            SET_ERR("haptic must be {enabled: bool, strength: short|medium|long}");
            return ESP_ERR_INVALID_ARG;
        }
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
                (icon && (!cJSON_IsString(icon) || (icon->valuestring[0] && !config_icon_ref_valid(icon->valuestring)))) ||
                (label && (!cJSON_IsString(label) || strlen(label->valuestring) > 47))) {
                SET_ERR("%s[index %d]: bad bg/icon/label", what, idx);
                return ESP_ERR_INVALID_ARG;
            }
            const cJSON *icol = cJSON_GetObjectItem(k, "icon_color");
            const cJSON *toggle = cJSON_GetObjectItem(k, "toggle");
            if ((icol && (!cJSON_IsString(icol) || !config_parse_color(icol->valuestring, &r, &g, &b))) || (toggle && !cJSON_IsBool(toggle))) {
                SET_ERR("%s[index %d]: bad icon_color (#RRGGBB) / toggle (true|false)", what, idx);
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
            /* side screen fields: same rules/limits as key labels; the 60x90 slot only exists for knob ids 1..6 */
            static const char *const dfields[] = { "label", "icon", "icon_color", "bg", "label_color", "label_size", "label_pos", "bar" };
            bool has_disp = false;
            for (size_t i = 0; i < sizeof(dfields) / sizeof(dfields[0]); i++) {
                has_disp = has_disp || cJSON_GetObjectItem(k, dfields[i]);
            }
            if (has_disp) {
                uint8_t r, g, b, t8;
                const cJSON *label = cJSON_GetObjectItem(k, "label");
                const cJSON *icon = cJSON_GetObjectItem(k, "icon");
                const cJSON *bg = cJSON_GetObjectItem(k, "bg");
                const cJSON *lcol = cJSON_GetObjectItem(k, "label_color");
                const cJSON *lsize = cJSON_GetObjectItem(k, "label_size");
                const cJSON *lpos = cJSON_GetObjectItem(k, "label_pos");
                const cJSON *bar = cJSON_GetObjectItem(k, "bar");
                const cJSON *icol = cJSON_GetObjectItem(k, "icon_color");
                if (idx < 1) {
                    SET_ERR("%s[index %d]: side screen fields need a knob index 1..6", what, idx);
                    return ESP_ERR_INVALID_ARG;
                }
                if ((lcol && (!cJSON_IsString(lcol) || !config_parse_color(lcol->valuestring, &r, &g, &b))) ||
                    (lsize && (!cJSON_IsString(lsize) || !config_label_size_parse(lsize->valuestring, &t8))) ||
                    (lpos && (!cJSON_IsString(lpos) || !config_label_pos_parse(lpos->valuestring, &t8))) ||
                    (bar && (!cJSON_IsString(bar) || !config_bar_parse(bar->valuestring, &t8)))) {
                    SET_ERR("%s[index %d]: bad label_color (#RRGGBB) / label_size (small|medium|large) / label_pos (top|center|bottom) / bar (none|horizontal|vertical)", what, idx);
                    return ESP_ERR_INVALID_ARG;
                }
                if ((bg && (!cJSON_IsString(bg) || !config_parse_color(bg->valuestring, &r, &g, &b))) ||
                    (icol && (!cJSON_IsString(icol) || !config_parse_color(icol->valuestring, &r, &g, &b))) ||
                    (icon && (!cJSON_IsString(icon) || (icon->valuestring[0] && !config_icon_ref_valid(icon->valuestring)))) ||
                    (label && (!cJSON_IsString(label) || strlen(label->valuestring) > 47))) {
                    SET_ERR("%s[index %d]: bad bg/icon/label/icon_color", what, idx);
                    return ESP_ERR_INVALID_ARG;
                }
            }
            const cJSON *rep = cJSON_GetObjectItem(k, "repeat");
            bool once_;
            if (rep && (!cJSON_IsString(rep) || !config_repeat_parse(rep->valuestring, &once_))) {
                SET_ERR("%s[index %d]: bad repeat (step|once)", what, idx);
                return ESP_ERR_INVALID_ARG;
            }
            const cJSON *dial = cJSON_GetObjectItem(k, "dial");
            if (dial) {
                const cJSON *dt = cJSON_GetObjectItem(dial, "type");
                if (idx < 1) {
                    SET_ERR("%s[index %d]: dial needs a knob index 1..6", what, idx);
                    return ESP_ERR_INVALID_ARG;
                }
                if (!cJSON_IsObject(dial) || !cJSON_IsString(dt) || strcmp(dt->valuestring, "service_dial") != 0) {
                    SET_ERR("%s[index %d]: dial must be an object with type \"service_dial\"", what, idx);
                    return ESP_ERR_INVALID_ARG;
                }
                if (validate_action_opt_ex(dial, what, true, err, err_len) != ESP_OK) {
                    return ESP_ERR_INVALID_ARG;
                }
            }
            const cJSON *val = cJSON_GetObjectItem(k, "value");
            const char *why = !val ? NULL : idx < 1 ? "needs a knob index 1..6" : dial ? "cannot be used together with dial" : value_problem(val);
            if (why) {
                SET_ERR("%s[index %d]: value %s", what, idx, why);
                return ESP_ERR_INVALID_ARG;
            }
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

/* ---------------------------------------------------------------- side-screen overlay / merge (pure) */

/* strlcpy() without depending on libc having it (the host tests build with older glibc) */
static void copy_str(char *dst, const char *src, size_t n)
{
    size_t l = strlen(src);
    l = l < n - 1 ? l : n - 1;
    memcpy(dst, src, l);
    dst[l] = 0;
}

bool config_knob_id_valid(int knob_id)
{
    return knob_id >= 1 && knob_id <= CONFIG_KNOB_SLOTS;
}

bool config_overlay_page_valid(int page)
{
    return page >= 0 && page < CONFIG_MAX_PAGES;
}

bool config_knob_value_valid(double value, double vmin, double vmax)
{
    return value == value && vmax > vmin && vmax - vmin <= 1e300;   /* NaN / empty or inverted range / overflowing span */
}

bool config_knob_label_valid(const config_knob_label_ov_t *ov)
{
    return ov && !(ov->label && strlen(ov->label) > 47) && !(ov->icon && ov->icon[0] && !config_icon_ref_valid(ov->icon));
}

void config_knob_overlay_set_label(knob_overlay_t *o, const config_knob_label_ov_t *ov)
{
    if (ov->label) {
        o->has_label = true;
        copy_str(o->label, ov->label, sizeof(o->label));
    }
    if (ov->icon) {
        o->has_icon = true;
        copy_str(o->icon, ov->icon, sizeof(o->icon));
    }
    if (ov->has_fg) {
        o->has_fg = true;
        memcpy(o->fg, ov->fg, 3);
    }
    if (ov->has_bg) {
        o->has_bg = true;
        memcpy(o->bg, ov->bg, 3);
    }
}

void config_knob_overlay_set_value(knob_overlay_t *o, double value, double vmin, double vmax)
{
    o->has_value = true;
    o->value = value;
    o->vmin = vmin;
    o->vmax = vmax;
}

void config_knob_overlay_show(knob_overlay_t *o, const char *label, bool has_value, double value, double vmin, double vmax)
{
    memset(o, 0, sizeof(*o));
    o->has_label = true;
    copy_str(o->label, label ? label : "", sizeof(o->label));
    if (has_value) {
        config_knob_overlay_set_value(o, value, vmin, vmax);
    }
}

/* "icon_color" of a key / knob entry, else the label colour */
static void icon_color(const cJSON *k, uint8_t lr, uint8_t lg, uint8_t lb, uint8_t *r, uint8_t *g, uint8_t *b)
{
    const cJSON *c = cJSON_GetObjectItem(k, "icon_color");
    if (!cJSON_IsString(c) || !config_parse_color(c->valuestring, r, g, b)) {
        *r = lr;
        *g = lg;
        *b = lb;
    }
}

/* REQ-0042: an on/off key starts with an unknown state */
void config_key_from_json(const cJSON *k, config_key_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!k) {
        return;
    }
    out->present = true;
    uint8_t r = 0, g = 0, b = 0;
    const cJSON *bg = cJSON_GetObjectItem(k, "bg");
    if (cJSON_IsString(bg)) {
        config_parse_color(bg->valuestring, &r, &g, &b);
    }
    out->bg565 = config_rgb565(r, g, b);
    const cJSON *ic = cJSON_GetObjectItem(k, "icon");
    if (cJSON_IsString(ic)) {
        copy_str(out->icon, ic->valuestring, sizeof(out->icon));
    }
    const cJSON *lb = cJSON_GetObjectItem(k, "label");
    if (cJSON_IsString(lb)) {
        copy_str(out->label, lb->valuestring, sizeof(out->label));
    }
    out->label_r = out->label_g = out->label_b = 0xff;
    out->label_size = CONFIG_LABEL_MEDIUM;
    out->label_pos = CONFIG_LABEL_CENTER;
    const cJSON *lc = cJSON_GetObjectItem(k, "label_color");
    if (cJSON_IsString(lc)) {
        config_parse_color(lc->valuestring, &out->label_r, &out->label_g, &out->label_b);
    }
    const cJSON *ls = cJSON_GetObjectItem(k, "label_size");
    if (cJSON_IsString(ls)) {
        config_label_size_parse(ls->valuestring, &out->label_size);
    }
    const cJSON *lp = cJSON_GetObjectItem(k, "label_pos");
    if (cJSON_IsString(lp)) {
        config_label_pos_parse(lp->valuestring, &out->label_pos);
    }
    icon_color(k, out->label_r, out->label_g, out->label_b, &out->icon_r, &out->icon_g, &out->icon_b);
    out->state = cJSON_IsTrue(cJSON_GetObjectItem(k, "toggle")) ? CONFIG_STATE_UNKNOWN : CONFIG_STATE_NONE;
}

void config_key_apply_overlay(const key_overlay_t *ov, config_key_t *out)
{
    if (!ov || !(ov->has_label || ov->has_bg || ov->has_state)) {
        return;
    }
    if (!out->present) { /* overlay on an unconfigured key */
        out->present = true;
        out->label_r = out->label_g = out->label_b = 0xff;
        out->icon_r = out->icon_g = out->icon_b = 0xff;
        out->label_size = CONFIG_LABEL_MEDIUM;
        out->label_pos = CONFIG_LABEL_CENTER;
    }
    if (ov->has_label) {
        copy_str(out->label, ov->label, sizeof(out->label));
    }
    if (ov->has_bg) {
        out->bg565 = config_rgb565(ov->r, ov->g, ov->b);
    }
    if (ov->has_state) {
        out->state = ov->state;
        copy_str(out->state_text, ov->state_text, sizeof(out->state_text));
    }
}

void config_key_text(config_key_t *out, const char *label, uint8_t size, uint16_t bg565)
{
    memset(out, 0, sizeof(*out));
    out->present = true;
    out->bg565 = bg565;
    out->label_r = out->label_g = out->label_b = 0xff;
    out->icon_r = out->icon_g = out->icon_b = 0xff;
    out->label_size = size;
    out->label_pos = CONFIG_LABEL_CENTER;
    snprintf(out->label, sizeof(out->label), "%s", label);
}

/* "min" / "max" of a value, 0 / 100 when left out */
static bool value_range(const cJSON *v, double *vmin, double *vmax)
{
    const cJSON *lo = cJSON_GetObjectItem(v, "min"), *hi = cJSON_GetObjectItem(v, "max");
    *vmin = lo ? lo->valuedouble : 0;
    *vmax = hi ? hi->valuedouble : 100;
    return (!lo || cJSON_IsNumber(lo)) && (!hi || cJSON_IsNumber(hi)) && config_knob_value_valid(0, *vmin, *vmax);
}

/* What is wrong with knobs[].value (REQ-0065), NULL = nothing */
static const char *value_problem(const cJSON *v)
{
    const cJSON *type = cJSON_GetObjectItem(v, "type"), *topic = cJSON_GetObjectItem(v, "topic"), *field = cJSON_GetObjectItem(v, "field"),
                *percent = cJSON_GetObjectItem(v, "percent");
    double lo, hi;
    if (!cJSON_IsObject(v) || !cJSON_IsString(type) || strcmp(type->valuestring, "mqtt") != 0) {
        return "must be an object with type \"mqtt\"";
    }
    /* a filter with + or # would mix the values of several devices */
    if (!cJSON_IsString(topic) || !topic->valuestring[0] || strlen(topic->valuestring) >= CONFIG_VALUE_TOPIC_LEN || strpbrk(topic->valuestring, "+#") ||
        !no_control(topic->valuestring)) {
        return "topic must be 1..127 bytes without + and #";
    }
    if (field && (!cJSON_IsString(field) || !field->valuestring[0] || strlen(field->valuestring) >= CONFIG_VALUE_FIELD_LEN || !no_control(field->valuestring))) {
        return "field must be 1..47 bytes";
    }
    if (!value_range(v, &lo, &hi)) {
        return "min / max must be numbers with min < max (0 / 100 when left out)";
    }
    if (percent && !cJSON_IsBool(percent)) {
        return "percent must be boolean";
    }
    return NULL;
}

bool config_knob_source_from_json(const cJSON *knob, config_knob_source_t *out)
{
    const cJSON *v = cJSON_GetObjectItem(knob, "value"), *field = cJSON_GetObjectItem(v, "field");
    if (!v || value_problem(v)) {
        return false;
    }
    copy_str(out->topic, cJSON_GetObjectItem(v, "topic")->valuestring, sizeof(out->topic));
    copy_str(out->field, field ? field->valuestring : "", sizeof(out->field));
    value_range(v, &out->vmin, &out->vmax);
    out->percent = cJSON_IsTrue(cJSON_GetObjectItem(v, "percent"));
    return true;
}

void config_knob_source_show(const config_knob_source_t *src, double value, config_knob_disp_t *out)
{
    out->present = out->has_value = true;
    out->value = value;
    out->vmin = src->vmin;
    out->vmax = src->vmax;
    if (src->percent) {
        const double p = (value - src->vmin) / (src->vmax - src->vmin) * 100;
        out->value = p <= 0 ? 0 : p >= 100 ? 100 : (double)(int)(p + 0.5);
        out->vmin = 0;
        out->vmax = 100;
    }
}

void config_knob_disp_init(config_knob_disp_t *out)
{
    memset(out, 0, sizeof(*out));
    out->label_r = out->label_g = out->label_b = 0xff;
    out->icon_r = out->icon_g = out->icon_b = 0xff;
    out->label_size = CONFIG_LABEL_SMALL;
    out->label_pos = CONFIG_LABEL_CENTER;
    out->bar = CONFIG_BAR_HORIZONTAL;
}

void config_knob_from_json(const cJSON *k, config_knob_disp_t *out)
{
    static const char *const fields[] = { "label", "icon", "icon_color", "bg", "label_color", "label_size", "label_pos", "bar" };
    for (size_t i = 0; k && i < sizeof(fields) / sizeof(fields[0]); i++) {
        out->present = out->present || cJSON_GetObjectItem(k, fields[i]);
    }
    if (!out->present) {
        return;
    }
    uint8_t r = 0, g = 0, b = 0;
    const cJSON *bg = cJSON_GetObjectItem(k, "bg");
    if (cJSON_IsString(bg)) {
        config_parse_color(bg->valuestring, &r, &g, &b);
    }
    out->bg565 = config_rgb565(r, g, b);
    const cJSON *ic = cJSON_GetObjectItem(k, "icon");
    if (cJSON_IsString(ic)) {
        copy_str(out->icon, ic->valuestring, sizeof(out->icon));
    }
    const cJSON *lb = cJSON_GetObjectItem(k, "label");
    if (cJSON_IsString(lb)) {
        copy_str(out->label, lb->valuestring, sizeof(out->label));
        copy_str(out->base_label, lb->valuestring, sizeof(out->base_label));
    }
    const cJSON *lc = cJSON_GetObjectItem(k, "label_color");
    if (cJSON_IsString(lc)) {
        config_parse_color(lc->valuestring, &out->label_r, &out->label_g, &out->label_b);
    }
    icon_color(k, out->label_r, out->label_g, out->label_b, &out->icon_r, &out->icon_g, &out->icon_b);
    const cJSON *ls = cJSON_GetObjectItem(k, "label_size");
    if (cJSON_IsString(ls)) {
        config_label_size_parse(ls->valuestring, &out->label_size);
    }
    const cJSON *lp = cJSON_GetObjectItem(k, "label_pos");
    if (cJSON_IsString(lp)) {
        config_label_pos_parse(lp->valuestring, &out->label_pos);
    }
    const cJSON *br = cJSON_GetObjectItem(k, "bar");
    if (cJSON_IsString(br)) {
        config_bar_parse(br->valuestring, &out->bar);
    }
}

void config_knob_apply_overlay(const knob_overlay_t *ov, config_knob_disp_t *out)
{
    if (!ov || !(ov->has_label || ov->has_icon || ov->has_fg || ov->has_bg || ov->has_value)) {
        return;
    }
    out->present = true;
    if (ov->has_label) {
        copy_str(out->label, ov->label, sizeof(out->label));
    }
    if (ov->has_icon) {
        copy_str(out->icon, ov->icon, sizeof(out->icon));
    }
    if (ov->has_fg) {
        out->label_r = ov->fg[0];
        out->label_g = ov->fg[1];
        out->label_b = ov->fg[2];
    }
    if (ov->has_bg) {
        out->bg565 = config_rgb565(ov->bg[0], ov->bg[1], ov->bg[2]);
    }
    if (ov->has_value) {
        out->has_value = true;
        out->value = ov->value;
        out->vmin = ov->vmin;
        out->vmax = ov->vmax;
    }
}
