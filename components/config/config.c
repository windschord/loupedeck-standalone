#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "freertos/task.h"
#include "esp_littlefs.h"
#include "esp_partition.h"
#include "config.h"

static const char *TAG = "config";

ESP_EVENT_DEFINE_BASE(CONFIG_EVENT);

static SemaphoreHandle_t s_lock;
static cJSON *s_root;
static int s_active_page;
static uint32_t s_gen;   /* config generation: bumped by swap_in() under s_lock, read lock-free (never 0 once a config is in) */
static config_storage_info_t s_info;

#define SET_ERR(...) do { if (err && err_len) snprintf(err, err_len, __VA_ARGS__); } while (0)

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

typedef enum { LOAD_MISSING, LOAD_INVALID, LOAD_OK } load_result_t;

static load_result_t load_file(cJSON **out, char *why, size_t why_len)
{
    *out = NULL;
    FILE *f = fopen(CONFIG_FILE_PATH, "r");
    if (!f) {
        if (errno == ENOENT) {
            return LOAD_MISSING;
        }
        /* REQ-0006: the file may exist but be unreadable right now (I/O error, ...). Treat it as invalid so it is
         * moved aside (or kept) instead of being overwritten by the defaults. */
        snprintf(why, why_len, "open failed: %s", strerror(errno));
        return LOAD_INVALID;
    }
    char *buf = malloc(CONFIG_MAX_BYTES + 2);
    if (!buf) {
        fclose(f);
        snprintf(why, why_len, "out of memory");
        return LOAD_INVALID;
    }
    size_t n = fread(buf, 1, CONFIG_MAX_BYTES + 1, f);
    fclose(f);
    buf[n] = 0;
    load_result_t r = LOAD_INVALID;
    if (n > CONFIG_MAX_BYTES) {
        snprintf(why, why_len, "file larger than %d bytes", CONFIG_MAX_BYTES);
    } else {
        cJSON *j = config_json_parse_limited(buf, why, why_len);
        if (j && config_validate(j, why, why_len) == ESP_OK) {
            *out = j;
            r = LOAD_OK;
        } else {
            cJSON_Delete(j);
        }
    }
    free(buf);
    return r;
}

static void page_snapshot_locked(config_page_snapshot_t *out);

static void swap_in(cJSON *root)
{
    config_page_snapshot_t snap;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *old = s_root;
    s_root = root;
    const cJSON *ap = cJSON_GetObjectItem(root, "active_page");
    s_active_page = cJSON_IsNumber(ap) ? (int)ap->valuedouble : 0;
    uint32_t g = s_gen + 1;
    __atomic_store_n(&s_gen, g ? g : 1, __ATOMIC_RELEASE);
    page_snapshot_locked(&snap);   /* the page of THIS config, taken with the swap: the event carries it */
    xSemaphoreGive(s_lock);
    cJSON_Delete(old);
    esp_err_t pe = esp_event_post(CONFIG_EVENT, CONFIG_EVT_RELOADED, &snap, sizeof(snap), pdMS_TO_TICKS(100));
    if (pe != ESP_OK) {
        /* the UI task will not hear of this replacement: a publisher applies the MQTT switch itself (act_mqtt.c) */
        ESP_LOGW(TAG, "CONFIG_EVT_RELOADED not posted (%s): redraw/on_page for this replacement is lost", esp_err_to_name(pe));
    }
}

uint32_t config_generation(void)
{
    return __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE);
}

static const char *const PART_LABEL = "littlefs";

static esp_err_t mount_fs(void)
{
    esp_vfs_littlefs_conf_t conf = {
        .base_path = CONFIG_MOUNT_POINT,
        .partition_label = PART_LABEL,
        .format_if_mount_failed = false, /* never wipe user data because of a (possibly transient) mount failure */
        .dont_mount = false,
    };
    return esp_vfs_littlefs_register(&conf);
}

/* REQ-0007: auto-format only a never-written partition (first two erase blocks all 0xFF, first boot) */
/* True if the first two erase blocks are all 0xFF: a never-written partition (first boot). */
static bool partition_is_blank(void)
{
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, PART_LABEL);
    if (!p) {
        return false;
    }
    uint8_t buf[256];
    for (size_t off = 0; off < 8192 && off < p->size; off += sizeof(buf)) {
        if (esp_partition_read(p, off, buf, sizeof(buf)) != ESP_OK) {
            return false;
        }
        for (size_t i = 0; i < sizeof(buf); i++) {
            if (buf[i] != 0xff) {
                return false;
            }
        }
    }
    return true;
}

static void note(const char *what, const char *detail)
{
    snprintf(s_info.note, sizeof(s_info.note), "%s%s%s", what, detail && detail[0] ? ": " : "", detail ? detail : "");
}

/* Install the default config (RAM always; flash best effort when `persist`). */
static esp_err_t install_default(bool persist)
{
    cJSON *root = make_default();
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    if (persist && s_info.mounted) {
        char *t = cJSON_PrintUnformatted(root);
        if (t) {
            if (save_text_atomic(t) != ESP_OK) {
                ESP_LOGW(TAG, "could not persist default config");
                note("could not persist default config", NULL);
            }
            free(t);
        }
    }
    swap_in(root);
    return ESP_OK;
}

/* REQ-0006: move a broken config to .bad / REQ-0007: retry a failed mount without formatting */
esp_err_t config_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }
    memset(&s_info, 0, sizeof(s_info));
    esp_err_t err = mount_fs();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "littlefs mount: %s; retrying once", esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(300));
        err = mount_fs();
    }
    if (err != ESP_OK && partition_is_blank()) {
        ESP_LOGI(TAG, "partition is blank (first boot): formatting");
        if (esp_littlefs_format(PART_LABEL) == ESP_OK && (err = mount_fs()) == ESP_OK) {
            s_info.blank_formatted = true;
        }
    }
    if (err != ESP_OK) {
        /* Do NOT format: the data may be recoverable (transient fault, newer layout, ...). Run on RAM defaults. */
        ESP_LOGE(TAG, "littlefs unavailable (%s): running with default config in RAM, nothing is persisted. "
                      "POST /api/storage/format to wipe and re-create the filesystem.", esp_err_to_name(err));
        note("flash storage unavailable", esp_err_to_name(err));
        return install_default(false);
    }
    s_info.mounted = true;
    mkdir(CONFIG_ICON_DIR, 0755);
    mkdir(CONFIG_FONT_DIR, 0755);

    cJSON *root = NULL;
    char why[96] = "";
    load_result_t lr = load_file(&root, why, sizeof(why));
    if (lr == LOAD_OK) {
        swap_in(root);
        return ESP_OK;
    }
    if (lr == LOAD_INVALID) {
        s_info.config_recovered = true;
        s_info.bad_saved = rename(CONFIG_FILE_PATH, CONFIG_BAD_PATH) == 0; /* replaces an older .bad: keep the last one */
        ESP_LOGW(TAG, "stored config invalid (%s); kept as %s (%s), using default", why, CONFIG_BAD_PATH,
                 s_info.bad_saved ? "saved" : "RENAME FAILED");
        note("config.json invalid", why);
        if (!s_info.bad_saved) {
            /* REQ-0006: the invalid file could not be moved aside, so writing the defaults would destroy it.
             * Run on RAM defaults and keep config.json as it is; the next save from the Web UI retries the rename
             * and, if that fails again, replaces it. */
            note("config.json invalid, .bad rename failed, not saved", why);
            s_info.invalid_kept = true;
            return install_default(false);
        }
    } else {
        ESP_LOGI(TAG, "no stored config; creating default");
    }
    return install_default(true);
}

void config_storage_info(config_storage_info_t *out)
{
    *out = s_info;
}

esp_err_t config_storage_format(void)
{
    ESP_LOGW(TAG, "formatting flash storage on request");
    esp_err_t err = esp_littlefs_format(PART_LABEL);
    if (err != ESP_OK) {
        note("format failed", esp_err_to_name(err));
        return err;
    }
    /* the formatted partition no longer holds the invalid config.json or its .bad copy */
    s_info.config_recovered = s_info.bad_saved = false;
    s_info.invalid_kept = false;
    if (!esp_littlefs_mounted(PART_LABEL) && (err = mount_fs()) != ESP_OK) {
        s_info.mounted = false;
        note("mount after format failed", esp_err_to_name(err));
        return err;
    }
    s_info.mounted = true;
    s_info.note[0] = 0;
    mkdir(CONFIG_ICON_DIR, 0755);
    mkdir(CONFIG_FONT_DIR, 0755);
    return install_default(true);
}

esp_err_t config_set_from_text(const char *text, char *err, size_t err_len)
{
    cJSON *j = config_json_parse_limited(text, err, err_len);
    if (!j) {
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
    bool overwrite_invalid = false;
    if (s_info.invalid_kept && s_info.mounted) {
        /* REQ-0006: the invalid config.json could not be moved aside at boot. Try again before replacing it;
         * if it still fails, the save goes ahead and overwrites it (the Web UI warns about this beforehand). */
        if (rename(CONFIG_FILE_PATH, CONFIG_BAD_PATH) == 0) {
            s_info.bad_saved = true;
            s_info.invalid_kept = false; /* gone from config.json whether or not the save below succeeds */
            note("config.json invalid", "moved to .bad on save");
            ESP_LOGW(TAG, "invalid config.json moved to %s before saving", CONFIG_BAD_PATH);
        } else {
            overwrite_invalid = true;
            ESP_LOGW(TAG, "invalid config.json still not moved aside; overwriting it");
        }
    }
    esp_err_t r = save_text_atomic(t);
    free(t);
    if (r != ESP_OK) {
        SET_ERR("saving to flash failed%s", s_info.mounted ? "" : " (storage not mounted: POST /api/storage/format)");
        cJSON_Delete(j);
        return r;
    }
    if (overwrite_invalid) {
        s_info.invalid_kept = false; /* the invalid file is replaced: never rename the new config.json */
        note("invalid config.json overwritten by save", ".bad rename failed");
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
    config_page_snapshot_t snap;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_root && idx >= 0 && idx < cJSON_GetArraySize(cJSON_GetObjectItem(s_root, "pages"))) {
        s_active_page = idx;
        page_snapshot_locked(&snap);   /* name + index + generation of the page this switch selected */
        r = ESP_OK;
    }
    xSemaphoreGive(s_lock);
    if (r == ESP_OK) {
        /* Runtime only: not persisted, to avoid flash wear on every page flip. */
        esp_event_post(CONFIG_EVENT, CONFIG_EVT_PAGE_CHANGED, &snap, sizeof(snap), pdMS_TO_TICKS(100));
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

uint32_t config_mqtt_uri_gen(char *out, size_t len)
{
    out[0] = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const cJSON *u = cJSON_GetObjectItem(cJSON_GetObjectItem(s_root, "mqtt"), "uri");
    if (cJSON_IsString(u)) {
        strlcpy(out, u->valuestring, len);
    }
    uint32_t g = s_gen;
    xSemaphoreGive(s_lock);
    return g;
}

void config_mqtt_uri(char *out, size_t len)
{
    (void)config_mqtt_uri_gen(out, len);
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

/* Called with s_lock held. The copy is stamped with the config generation it came from ("_cfg_gen"; a key of the same
 * name in the user's JSON is overwritten): the script queue drops it if the config was replaced before it runs. */
static cJSON *dup_item(const cJSON *it)
{
    cJSON *c = (it && cJSON_IsObject(it)) ? cJSON_Duplicate(it, true) : NULL;
    if (c) {
        cJSON_DeleteItemFromObject(c, "_cfg_gen");
        cJSON_AddNumberToObject(c, "_cfg_gen", (double)s_gen);
    }
    return c;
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

static void page_snapshot_locked(config_page_snapshot_t *out)
{
    out->gen = s_gen;
    out->idx = s_active_page;
    out->name[0] = 0;
    const cJSON *p = cJSON_GetArrayItem(cJSON_GetObjectItem(s_root, "pages"), s_active_page);
    const cJSON *n = p ? cJSON_GetObjectItem(p, "name") : NULL;
    if (cJSON_IsString(n)) {
        strlcpy(out->name, n->valuestring, sizeof(out->name));
    }
}

void config_active_page_snapshot(config_page_snapshot_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    page_snapshot_locked(out);
    xSemaphoreGive(s_lock);
}

int config_active_page_info(char *name, size_t len)
{
    config_page_snapshot_t s;
    config_active_page_snapshot(&s);
    if (name && len) {
        strlcpy(name, s.name, len);
    }
    return s.idx;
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
