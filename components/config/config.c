#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_littlefs.h"
#include "config.h"

static const char *TAG = "config";

ESP_EVENT_DEFINE_BASE(CONFIG_EVENT);

static SemaphoreHandle_t s_lock;
static cJSON *s_root;
static int s_active_page;
static config_action_validator_t s_validator;

/* ---- runtime overlays (never persisted); guarded by s_lock ---- */
typedef struct {
    bool has_label, has_bg;
    uint8_t r, g, b;
    char label[48];
} key_overlay_t;
static key_overlay_t *s_kov;                 /* [CONFIG_MAX_PAGES][CONFIG_MAX_KEY_INDEX + 1], allocated lazily */
static bool s_btn_has[8];
static uint8_t s_btn_rgb[8][3];
static int s_bright_ov = -1;
#define KOV(p, k) (s_kov[(p) * (CONFIG_MAX_KEY_INDEX + 1) + (k)])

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

/* ---------------------------------------------------------------- storage */

static cJSON *make_default(void)
{
    static const char def[] =
        "{\"brightness\":6,\"active_page\":0,\"mqtt\":{\"uri\":\"\"},\"pages\":[{\"name\":\"Home\","
        "\"keys\":[{\"index\":0,\"bg\":\"#0050A0\",\"label\":\"Page 2\",\"action\":{\"type\":\"page\",\"page\":1}},"
        "{\"index\":1,\"bg\":\"#A03000\",\"label\":\"HTTP\",\"action\":{\"type\":\"http\",\"method\":\"GET\",\"url\":\"http://example.com/\"}}],"
        "\"knobs\":[],\"buttons\":[{\"index\":0,\"color\":\"#FF0000\"}]},"
        "{\"name\":\"Second\",\"keys\":[{\"index\":0,\"bg\":\"#00A050\",\"label\":\"Back\",\"action\":{\"type\":\"page\",\"page\":0}}],"
        "\"knobs\":[],\"buttons\":[]}]}";
    return cJSON_Parse(def);
}

static esp_err_t save_text_atomic(const char *text)
{
    const char *tmp = CONFIG_FILE_PATH ".tmp";
    FILE *f = fopen(tmp, "w");
    if (!f) {
        ESP_LOGE(TAG, "open %s failed", tmp);
        return ESP_FAIL;
    }
    size_t n = strlen(text);
    bool ok = fwrite(text, 1, n, f) == n;
    ok = (fflush(f) == 0) && ok;
    ok = (fsync(fileno(f)) == 0) && ok;
    ok = (fclose(f) == 0) && ok;
    if (!ok) {
        unlink(tmp);
        return ESP_FAIL;
    }
    if (rename(tmp, CONFIG_FILE_PATH) != 0) {
        unlink(tmp);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static cJSON *load_file(void)
{
    FILE *f = fopen(CONFIG_FILE_PATH, "r");
    if (!f) {
        return NULL;
    }
    char *buf = malloc(CONFIG_MAX_BYTES + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t n = fread(buf, 1, CONFIG_MAX_BYTES, f);
    fclose(f);
    buf[n] = 0;
    cJSON *j = cJSON_Parse(buf);
    free(buf);
    return j;
}

static void swap_in(cJSON *root)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *old = s_root;
    s_root = root;
    const cJSON *ap = cJSON_GetObjectItem(root, "active_page");
    s_active_page = cJSON_IsNumber(ap) ? (int)ap->valuedouble : 0;
    xSemaphoreGive(s_lock);
    cJSON_Delete(old);
    esp_event_post(CONFIG_EVENT, CONFIG_EVT_RELOADED, NULL, 0, pdMS_TO_TICKS(100));
}

esp_err_t config_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }
    esp_vfs_littlefs_conf_t conf = {
        .base_path = CONFIG_MOUNT_POINT,
        .partition_label = "littlefs",
        .format_if_mount_failed = true,
        .dont_mount = false,
    };
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "littlefs mount: %s", esp_err_to_name(err));
        return err;
    }
    mkdir(CONFIG_ICON_DIR, 0755);
    mkdir(CONFIG_FONT_DIR, 0755);

    cJSON *root = load_file();
    char e[96] = "";
    if (!root || config_validate(root, e, sizeof(e)) != ESP_OK) {
        if (root) {
            ESP_LOGW(TAG, "stored config invalid (%s); using default", e);
        } else {
            ESP_LOGI(TAG, "no stored config; creating default");
        }
        cJSON_Delete(root);
        root = make_default();
        if (!root) {
            return ESP_ERR_NO_MEM;
        }
        char *t = cJSON_PrintUnformatted(root);
        if (t) {
            if (save_text_atomic(t) != ESP_OK) {
                ESP_LOGW(TAG, "could not persist default config");
            }
            free(t);
        }
    }
    swap_in(root);
    return ESP_OK;
}

esp_err_t config_set_from_text(const char *text, char *err, size_t err_len)
{
    cJSON *j = cJSON_Parse(text);
    if (!j) {
        SET_ERR("JSON parse error");
        return ESP_ERR_INVALID_ARG;
    }
    if (config_validate(j, err, err_len) != ESP_OK) {
        cJSON_Delete(j);
        return ESP_ERR_INVALID_ARG;
    }
    char *t = cJSON_PrintUnformatted(j);
    if (!t) {
        cJSON_Delete(j);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t r = save_text_atomic(t);
    free(t);
    if (r != ESP_OK) {
        SET_ERR("saving to flash failed");
        cJSON_Delete(j);
        return r;
    }
    swap_in(j);
    return ESP_OK;
}

char *config_to_text(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    char *t = s_root ? cJSON_PrintUnformatted(s_root) : NULL;
    xSemaphoreGive(s_lock);
    return t;
}

/* ---------------------------------------------------------------- accessors (all under the lock) */

static const cJSON *page_at(int page)
{
    const cJSON *pages = cJSON_GetObjectItem(s_root, "pages");
    int n = cJSON_GetArraySize(pages);
    if (page < 0) {
        page = s_active_page;
    }
    return (page >= 0 && page < n) ? cJSON_GetArrayItem(pages, page) : NULL;
}

static const cJSON *find_idx(const cJSON *arr, int idx)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        const cJSON *i = cJSON_GetObjectItem(it, "index");
        if (cJSON_IsNumber(i) && (int)i->valuedouble == idx) {
            return it;
        }
    }
    return NULL;
}

int config_page_count(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = cJSON_GetArraySize(cJSON_GetObjectItem(s_root, "pages"));
    xSemaphoreGive(s_lock);
    return n;
}

int config_active_page(void)
{
    return s_active_page;
}

esp_err_t config_set_active_page(int idx)
{
    esp_err_t r = ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_root && idx >= 0 && idx < cJSON_GetArraySize(cJSON_GetObjectItem(s_root, "pages"))) {
        s_active_page = idx;
        r = ESP_OK;
    }
    xSemaphoreGive(s_lock);
    if (r == ESP_OK) {
        /* Runtime only: not persisted, to avoid flash wear on every page flip. */
        esp_event_post(CONFIG_EVENT, CONFIG_EVT_PAGE_CHANGED, &idx, sizeof(idx), pdMS_TO_TICKS(100));
    }
    return r;
}

esp_err_t config_set_active_page_by_name(const char *name)
{
    int found = -1, i = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const cJSON *p;
    cJSON_ArrayForEach(p, cJSON_GetObjectItem(s_root, "pages")) {
        const cJSON *n = cJSON_GetObjectItem(p, "name");
        if (cJSON_IsString(n) && strcmp(n->valuestring, name) == 0) {
            found = i;
            break;
        }
        i++;
    }
    xSemaphoreGive(s_lock);
    return found >= 0 ? config_set_active_page(found) : ESP_ERR_NOT_FOUND;
}

int config_brightness(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const cJSON *b = cJSON_GetObjectItem(s_root, "brightness");
    int v = cJSON_IsNumber(b) ? (int)b->valuedouble : 6;
    if (s_bright_ov >= 0) {
        v = s_bright_ov;
    }
    xSemaphoreGive(s_lock);
    return v;
}

void config_mqtt_uri(char *out, size_t len)
{
    out[0] = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const cJSON *u = cJSON_GetObjectItem(cJSON_GetObjectItem(s_root, "mqtt"), "uri");
    if (cJSON_IsString(u)) {
        strlcpy(out, u->valuestring, len);
    }
    xSemaphoreGive(s_lock);
}

bool config_get_key(int page, int key_index, config_key_t *out)
{
    memset(out, 0, sizeof(*out));
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int rp = page < 0 ? s_active_page : page;
    const key_overlay_t *ov = (s_kov && rp >= 0 && rp < CONFIG_MAX_PAGES && key_index >= 0 && key_index <= CONFIG_MAX_KEY_INDEX)
                                  ? &KOV(rp, key_index) : NULL;
    const cJSON *k = find_idx(cJSON_GetObjectItem(page_at(page), "keys"), key_index);
    if (k) {
        out->present = true;
        uint8_t r = 0, g = 0, b = 0;
        const cJSON *bg = cJSON_GetObjectItem(k, "bg");
        if (cJSON_IsString(bg)) {
            config_parse_color(bg->valuestring, &r, &g, &b);
        }
        out->bg565 = config_rgb565(r, g, b);
        const cJSON *ic = cJSON_GetObjectItem(k, "icon");
        if (cJSON_IsString(ic)) {
            strlcpy(out->icon, ic->valuestring, sizeof(out->icon));
        }
        const cJSON *lb = cJSON_GetObjectItem(k, "label");
        if (cJSON_IsString(lb)) {
            strlcpy(out->label, lb->valuestring, sizeof(out->label));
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
    }
    if (ov && (ov->has_label || ov->has_bg)) {
        if (!out->present) { /* overlay on an unconfigured key */
            out->present = true;
            out->label_r = out->label_g = out->label_b = 0xff;
            out->label_size = CONFIG_LABEL_MEDIUM;
            out->label_pos = CONFIG_LABEL_CENTER;
        }
        if (ov->has_label) {
            strlcpy(out->label, ov->label, sizeof(out->label));
        }
        if (ov->has_bg) {
            out->bg565 = config_rgb565(ov->r, ov->g, ov->b);
        }
    }
    xSemaphoreGive(s_lock);
    return out->present;
}

static cJSON *dup_item(const cJSON *it)
{
    return (it && cJSON_IsObject(it)) ? cJSON_Duplicate(it, true) : NULL;
}

cJSON *config_dup_key_action(int page, int key_index)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *a = dup_item(cJSON_GetObjectItem(find_idx(cJSON_GetObjectItem(page_at(page), "keys"), key_index), "action"));
    xSemaphoreGive(s_lock);
    return a;
}

cJSON *config_dup_knob_action(int page, int knob_id, config_knob_act_t which)
{
    static const char *const names[] = { "cw", "ccw", "press" };
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *a = dup_item(cJSON_GetObjectItem(find_idx(cJSON_GetObjectItem(page_at(page), "knobs"), knob_id), names[which]));
    xSemaphoreGive(s_lock);
    return a;
}

cJSON *config_dup_button_action(int page, int button_index)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *a = dup_item(cJSON_GetObjectItem(find_idx(cJSON_GetObjectItem(page_at(page), "buttons"), button_index), "action"));
    xSemaphoreGive(s_lock);
    return a;
}

bool config_get_button_color(int page, int button_index, uint8_t *r, uint8_t *g, uint8_t *b)
{
    bool ok = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (button_index >= 0 && button_index < 8 && s_btn_has[button_index]) {
        *r = s_btn_rgb[button_index][0];
        *g = s_btn_rgb[button_index][1];
        *b = s_btn_rgb[button_index][2];
        ok = true;
    } else {
        const cJSON *c = cJSON_GetObjectItem(find_idx(cJSON_GetObjectItem(page_at(page), "buttons"), button_index), "color");
        if (cJSON_IsString(c)) {
            ok = config_parse_color(c->valuestring, r, g, b);
        }
    }
    xSemaphoreGive(s_lock);
    return ok;
}

/* ---------------------------------------------------------------- runtime overlays */

static key_overlay_t *overlay_slot(int page, int key_index)  /* s_lock held */
{
    if (page < 0) {
        page = s_active_page;
    }
    if (page < 0 || page >= CONFIG_MAX_PAGES || key_index < 0 || key_index > CONFIG_MAX_KEY_INDEX) {
        return NULL;
    }
    if (!s_kov) {
        s_kov = calloc(CONFIG_MAX_PAGES * (CONFIG_MAX_KEY_INDEX + 1), sizeof(key_overlay_t));
        if (!s_kov) {
            return NULL;
        }
    }
    return &KOV(page, key_index);
}

esp_err_t config_overlay_key_label(int page, int key_index, const char *label)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    key_overlay_t *o = overlay_slot(page, key_index);
    if (o) {
        o->has_label = true;
        strlcpy(o->label, label ? label : "", sizeof(o->label));
    }
    xSemaphoreGive(s_lock);
    return o ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t config_overlay_key_bg(int page, int key_index, uint8_t r, uint8_t g, uint8_t b)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    key_overlay_t *o = overlay_slot(page, key_index);
    if (o) {
        o->has_bg = true;
        o->r = r;
        o->g = g;
        o->b = b;
    }
    xSemaphoreGive(s_lock);
    return o ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t config_overlay_button_color(int button_index, uint8_t r, uint8_t g, uint8_t b)
{
    if (button_index < 0 || button_index >= 8) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_btn_has[button_index] = true;
    s_btn_rgb[button_index][0] = r;
    s_btn_rgb[button_index][1] = g;
    s_btn_rgb[button_index][2] = b;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

esp_err_t config_overlay_brightness(int level)
{
    if (level < 0 || level > 10) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_bright_ov = level;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

esp_err_t config_overlay_clear(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_kov) {
        memset(s_kov, 0, CONFIG_MAX_PAGES * (CONFIG_MAX_KEY_INDEX + 1) * sizeof(key_overlay_t));
    }
    memset(s_btn_has, 0, sizeof(s_btn_has));
    s_bright_ov = -1;
    xSemaphoreGive(s_lock);
    return config_request_redraw();
}

esp_err_t config_request_redraw(void)
{
    return esp_event_post(CONFIG_EVENT, CONFIG_EVT_OVERLAY_CHANGED, NULL, 0, 0);
}

int config_active_page_info(char *name, size_t len)
{
    int idx;
    if (name && len) {
        name[0] = 0;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    idx = s_active_page;
    if (name && len) {
        const cJSON *p = cJSON_GetArrayItem(cJSON_GetObjectItem(s_root, "pages"), idx);
        const cJSON *n = p ? cJSON_GetObjectItem(p, "name") : NULL;
        if (cJSON_IsString(n)) {
            strlcpy(name, n->valuestring, len);
        }
    }
    xSemaphoreGive(s_lock);
    return idx;
}

bool config_page_name(int idx, char *out, size_t len)
{
    bool ok = false;
    out[0] = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const cJSON *p = cJSON_GetArrayItem(cJSON_GetObjectItem(s_root, "pages"), idx);
    if (p) {
        const cJSON *n = cJSON_GetObjectItem(p, "name");
        if (cJSON_IsString(n)) {
            strlcpy(out, n->valuestring, len);
        }
        ok = true;
    }
    xSemaphoreGive(s_lock);
    return ok;
}
