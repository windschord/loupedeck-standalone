#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "freertos/task.h"
#include "config.h"
#include "config_format.h"
#include "config_history.h"
#include "flash_migrate.h"
#include "storage.h"
#include "config_internal.h"
#include "default_config.h"

static const char *TAG = "config";

ESP_EVENT_DEFINE_BASE(CONFIG_EVENT);

#define TIME_PLAUSIBLE 1577836800   /* 2020-01-01: files written without a known time carry an earlier date */

static SemaphoreHandle_t s_lock;
static cJSON *s_root;
static int s_active_page;
static uint32_t s_cfg_gen;                   /* bumped (under s_lock) together with every config swap; read with config_generation() */
static config_storage_info_t s_info;

/* Why the running config is not the one on the card, i.e. what the next save would destroy. (An invalid config.json that is
 * in .bad as well needs nothing special: SAVE_NORMAL.) */
static enum { SAVE_NORMAL, SAVE_KEEP_OLD /* config.json is unreadable, or invalid and not in .bad */,
              SAVE_KEEP_FORMAT /* config.json has an older format and is not in its config.json.format-N yet */,
              SAVE_REFUSED /* the settings in the flash are not copied yet */ } s_save_mode;
/* config.json is a complete JSON document that only this firmware does not accept: a version to go back to (REQ-0028) */
static bool s_rejected;
static int s_file_format;                    /* the format of the config.json that load_file() has read; 0: broken */
static int s_format = CONFIG_FORMAT;         /* the host tests change these two */
static const config_step_t *s_steps = config_steps;

/* Exists once the settings of an older firmware were taken over from the flash, or there were none. From then on the flash
 * is never looked at again: it would bring back old or deleted data. */
#define TAKEN_OVER_NAME "flash-taken-over.txt"
#define TAKEN_OVER_PATH STORAGE_DATA_DIR "/" TAKEN_OVER_NAME

#define SET_ERR(...) do { if (err && err_len) snprintf(err, err_len, __VA_ARGS__); } while (0)

/* ---- runtime overlays (never persisted); guarded by s_lock ---- */
/* side screens: per page and knob id (1..6); knob_overlay_t is in config_internal.h */
#define KNOB_SLOTS CONFIG_KNOB_SLOTS
static knob_overlay_t *s_nov;                /* [CONFIG_MAX_PAGES][KNOB_SLOTS], allocated lazily */
#define NOV(p, k) (s_nov[(p) * KNOB_SLOTS + ((k) - 1)])
static key_overlay_t *s_kov;                 /* [CONFIG_MAX_PAGES][CONFIG_MAX_KEY_INDEX + 1], allocated lazily */
static bool s_btn_has[8];
static uint8_t s_btn_rgb[8][3];
static int s_bright_ov = -1;
#define KOV(p, k) (s_kov[(p) * (CONFIG_MAX_KEY_INDEX + 1) + (k)])


/* ---------------------------------------------------------------- storage */

static cJSON *make_default(void)
{
#ifdef CONFIG_LDP_TEST_DEFAULTS
    static const char def[] =
        "{\"brightness\":6,\"active_page\":0,\"mqtt\":{\"uri\":\"\"},\"pages\":[{\"name\":\"Test\",\"keys\":["
        "{\"index\":0,\"bg\":\"#303030\",\"label\":\"K0\",\"label_size\":\"medium\"},{\"index\":1,\"bg\":\"#303030\",\"label\":\"K1\",\"label_size\":\"medium\"},{\"index\":2,\"bg\":\"#303030\",\"label\":\"K2\",\"label_size\":\"medium\"},{\"index\":3,\"bg\":\"#303030\",\"label\":\"K3\",\"label_size\":\"medium\"},{\"index\":4,\"bg\":\"#303030\",\"label\":\"K4\",\"label_size\":\"medium\"},{\"index\":5,\"bg\":\"#303030\",\"label\":\"K5\",\"label_size\":\"medium\"},{\"index\":6,\"bg\":\"#303030\",\"label\":\"K6\",\"label_size\":\"medium\"},{\"index\":7,\"bg\":\"#303030\",\"label\":\"K7\",\"label_size\":\"medium\"},{\"index\":8,\"bg\":\"#303030\",\"label\":\"K8\",\"label_size\":\"medium\"},{\"index\":9,\"bg\":\"#303030\",\"label\":\"K9\",\"label_size\":\"medium\"},{\"index\":10,\"bg\":\"#303030\",\"label\":\"K10\",\"label_size\":\"medium\"},{\"index\":11,\"bg\":\"#303030\",\"label\":\"K11\",\"label_size\":\"medium\"}],\"button_color\":\"#00A0FF\",\"knobs\":["
        "{\"index\":1,\"label\":\"N1\",\"bg\":\"#802020\",\"bar\":\"horizontal\"},{\"index\":2,\"label\":\"N2\",\"bg\":\"#206020\",\"bar\":\"horizontal\"},{\"index\":3,\"label\":\"N3\",\"bg\":\"#202080\",\"bar\":\"horizontal\"},{\"index\":4,\"label\":\"N4\",\"bg\":\"#806020\",\"bar\":\"horizontal\"},{\"index\":5,\"label\":\"N5\",\"bg\":\"#602080\",\"bar\":\"horizontal\"},{\"index\":6,\"label\":\"N6\",\"bg\":\"#207070\",\"bar\":\"horizontal\"}"
        "]},"
        "{\"name\":\"Test2\",\"button_color\":\"#FF8000\",\"keys\":["
        "{\"index\":0,\"bg\":\"#602000\",\"label\":\"P2-K0\",\"label_size\":\"medium\"},"
        "{\"index\":1,\"bg\":\"#602000\",\"label\":\"P2-K1\",\"label_size\":\"medium\"},"
        "{\"index\":2,\"bg\":\"#206020\",\"label\":\"P2-K2\",\"label_size\":\"medium\"},"
        "{\"index\":3,\"bg\":\"#206020\",\"label\":\"P2-K3\",\"label_size\":\"medium\"}],"
        "\"knobs\":[{\"index\":1,\"label\":\"P2-N1\",\"bg\":\"#602000\",\"bar\":\"horizontal\"}]}]}"
        ;
    return cJSON_Parse(def);
#else
    return cJSON_Parse(DEFAULT_CONFIG);
#endif
}

/* The built-in config is always written for the current format, so it must not be converted. */
static cJSON *numbered_default(void)
{
    cJSON *root = make_default();
    if (root && !config_set_format(root, s_format)) {
        cJSON_Delete(root);
        root = NULL;
    }
    return root;
}

static esp_err_t save_text(const char *text)
{
    esp_err_t err = storage_write_file(CONFIG_FILE_PATH, text, strlen(text));
    if (err != ESP_OK) {
        storage_io_failed("saving config.json");
    }
    return err;
}

static void format_path(char out[STORAGE_PATH_MAX])
{
    snprintf(out, STORAGE_PATH_MAX, CONFIG_FILE_PATH ".format-%d", s_file_format);
}

/* REQ-0038: a config.json of an older format is kept as it was, one file per format (the last one) */
static esp_err_t keep_format_file(void)
{
    char path[STORAGE_PATH_MAX];
    format_path(path);
    if (config_same_content(CONFIG_FILE_PATH, path)) {
        return ESP_OK;
    }
    esp_err_t err = storage_copy_file(CONFIG_FILE_PATH, path);
    if (err != ESP_OK) {
        storage_io_failed("keeping config.json of an older format");
    }
    return err;
}

esp_err_t config_check(cJSON *j, char *err, size_t err_len)
{
    int from;
    esp_err_t r = config_convert(j, s_format, s_steps, &from, err, err_len);
    return r == ESP_OK ? config_validate(j, err, err_len) : r;
}

/* The firmware sets the format, the time of saving and (when a version is restored) the number of versions by itself. They do not
 * count for the limit: else settings that were accepted once could not be saved or restored any more. */
static size_t own_bytes(const cJSON *root)
{
    static const char *const own[] = { "format", "saved_at", "history" };
    size_t sum = 0;
    for (size_t i = 0; i < sizeof(own) / sizeof(own[0]); i++) {
        const cJSON *n = cJSON_GetObjectItem(root, own[i]);
        char *v = cJSON_IsNumber(n) ? cJSON_PrintUnformatted(n) : NULL;
        if (v) {
            sum += strlen(",\"\":") + strlen(own[i]) + strlen(v);
        }
        free(v);
    }
    return sum;
}

/* `len`: the size of `root` as text */
static esp_err_t check_size(const cJSON *root, size_t len, char *err, size_t err_len)
{
    if (len > CONFIG_MAX_BYTES + own_bytes(root)) {
        SET_ERR("config larger than %d bytes", CONFIG_MAX_BYTES);
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

/* LOAD_OLD: valid after the conversion, which is only in RAM yet */
typedef enum { LOAD_MISSING, LOAD_UNREADABLE, LOAD_INVALID, LOAD_NEWER, LOAD_OLD, LOAD_OK } load_result_t;

/* REQ-0051 */
int config_newer_format(void)
{
    static const char *const paths[] = { CONFIG_FILE_PATH, CONFIG_FILE_PATH STORAGE_TMP_SUFFIX /* a save that was interrupted */ };
    int newer = 0;
    char *buf = malloc(CONFIG_MAX_FILE_BYTES + 1);
    for (size_t i = 0; buf && i < sizeof(paths) / sizeof(paths[0]); i++) {
        FILE *f = fopen(paths[i], "r");
        if (!f) {
            continue;
        }
        buf[fread(buf, 1, CONFIG_MAX_FILE_BYTES, f)] = 0;
        fclose(f);
        cJSON *j = config_json_parse_limited(buf, NULL, 0);     /* broken or cut short: config_init() looks at it */
        const int n = j ? config_format_of(j) : 0;
        cJSON_Delete(j);
        newer = n > s_format && n > newer ? n : newer;
    }
    free(buf);
    return newer;
}

static load_result_t load_file(cJSON **out, char *why, size_t why_len)
{
    *out = NULL;
    s_rejected = false;
    s_file_format = 0;
    FILE *f = fopen(CONFIG_FILE_PATH, "r");
    if (!f) {
        const bool missing = errno == ENOENT;
        snprintf(why, why_len, "%s", strerror(errno));
        return missing && !storage_interrupted(CONFIG_FILE_PATH) ? LOAD_MISSING : LOAD_UNREADABLE;
    }
    char *buf = malloc(CONFIG_MAX_FILE_BYTES + 2);
    if (!buf) {
        fclose(f);
        snprintf(why, why_len, "out of memory");
        return LOAD_UNREADABLE;
    }
    size_t n = fread(buf, 1, CONFIG_MAX_FILE_BYTES + 1, f);
    bool read_error = ferror(f) != 0 || (n == 0 && storage_interrupted(CONFIG_FILE_PATH));
    fclose(f);
    if (read_error) {
        free(buf);
        snprintf(why, why_len, "read error");
        return LOAD_UNREADABLE;
    }
    buf[n] = 0;
    load_result_t r = LOAD_INVALID;
    if (n > CONFIG_MAX_FILE_BYTES) {
        snprintf(why, why_len, "config larger than %d bytes", CONFIG_MAX_BYTES);
    } else {
        cJSON *j = config_json_parse_limited(buf, why, why_len);
        s_file_format = j ? config_format_of(j) : 0;
        /* a newer format may have another limit: that file is not broken */
        esp_err_t e = !j ? ESP_FAIL : s_file_format > s_format ? ESP_OK : check_size(j, n, why, why_len);
        e = e == ESP_OK ? config_check(j, why, why_len) : e;
        if (e == ESP_OK) {
            *out = j;
            r = s_file_format < s_format ? LOAD_OLD : LOAD_OK;
        } else {
            r = e == ESP_ERR_NOT_SUPPORTED ? LOAD_NEWER : LOAD_INVALID;
            s_rejected = j != NULL;
            cJSON_Delete(j);
        }
    }
    free(buf);
    return r;
}

static void swap_in(cJSON *root)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *old = s_root;
    s_root = root;
    __atomic_add_fetch(&s_cfg_gen, 1, __ATOMIC_ACQ_REL);   /* same critical section as the swap: a reader that sees the old value saw (or will re-check against) the old config */
    const cJSON *ap = cJSON_GetObjectItem(root, "active_page");
    s_active_page = cJSON_IsNumber(ap) ? (int)ap->valuedouble : 0;
    xSemaphoreGive(s_lock);
    cJSON_Delete(old);
    if (esp_event_post(CONFIG_EVENT, CONFIG_EVT_RELOADED, NULL, 0, pdMS_TO_TICKS(100)) != ESP_OK) {
        /* not fatal: consumers that cache config-derived state compare config_generation() (the dial task does at every wake) */
        ESP_LOGW(TAG, "config reload event not posted (event queue full)");
    }
}

uint32_t config_generation(void)
{
    return __atomic_load_n(&s_cfg_gen, __ATOMIC_ACQUIRE);
}

static void note(const char *what, const char *detail)
{
    snprintf(s_info.note, sizeof(s_info.note), "%s%s%s", what, detail && detail[0] ? ": " : "", detail ? detail : "");
}

/* REQ-0038: put the converted settings on the card, but only after the file they come from was kept. If that fails, config.json
 * stays as it is and the next boot converts it again. Only if the card fails while config.json is overwritten and then cannot
 * take the old file back either, the next boot finishes writing the converted one instead; the old one is in .format-N. */
static void store_converted(cJSON *root)
{
    s_info.converted_from = s_file_format;
    struct stat st;
    const bool have_time = stat(CONFIG_FILE_PATH, &st) == 0;
    const struct utimbuf saved = { .actime = have_time ? st.st_mtime : 0, .modtime = have_time ? st.st_mtime : 0 };
    char *t = cJSON_PrintUnformatted(root);
    bool ok = keep_format_file() == ESP_OK;
    s_save_mode = ok ? SAVE_NORMAL : SAVE_KEEP_FORMAT;
    ok = ok && t && check_size(root, strlen(t), NULL, 0) == ESP_OK && save_text(t) == ESP_OK;
    free(t);
    if (!ok) {
        if (s_save_mode == SAVE_NORMAL) {
            char kept[STORAGE_PATH_MAX];
            format_path(kept);
            if (storage_undo_write(CONFIG_FILE_PATH, kept) == ESP_OK && have_time) {
                utime(CONFIG_FILE_PATH, &saved);
            }
        }
        s_info.convert_failed = true;
        note("the converted settings could not be stored", NULL);
    } else if (have_time) {     /* when these settings were saved, for the history */
        utime(CONFIG_FILE_PATH, &saved);
    }
    ESP_LOGW(TAG, "config.json converted from format %d to %d%s", s_info.converted_from, s_format, ok ? "" : ", NOT STORED");
}

/* Install the default config in RAM and, if `persist`, on the card. */
static esp_err_t install_default(bool persist)
{
    cJSON *root = numbered_default();
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    s_info.degraded = !persist;
    if (persist) {
        char *t = cJSON_PrintUnformatted(root);
        if (!t || save_text(t) != ESP_OK) {
            ESP_LOGW(TAG, "could not persist default config");
            s_info.degraded = true;
            note("could not persist default config", NULL);
        }
        free(t);
    }
    swap_in(root);
    return ESP_OK;
}

/* ESP_OK, ESP_ERR_NOT_FOUND or ESP_FAIL: cannot be read */
static esp_err_t taken_over(void)
{
    struct stat st;
    return stat(TAKEN_OVER_PATH, &st) == 0 ? ESP_OK : errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
}

static esp_err_t set_taken_over(void)
{
    static const char text[] = "Settings in the internal flash (older firmware) are not read any more. Do not delete this file.\n";
    esp_err_t err = taken_over() == ESP_OK ? ESP_OK : storage_write_file(TAKEN_OVER_PATH, text, sizeof(text) - 1);
    if (err != ESP_OK) {
        storage_io_failed("writing " TAKEN_OVER_NAME);
    }
    return err;
}

static void make_dirs(void)
{
    static const char *const dirs[] = { STORAGE_DATA_DIR, CONFIG_ICON_DIR, CONFIG_FONT_DIR, CONFIG_SCRIPT_DIR,
                                       CONFIG_HISTORY_DIR };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        if (mkdir(dirs[i], 0755) != 0 && errno != EEXIST) {
            storage_io_failed(dirs[i]);
        }
        storage_recover_dir(dirs[i]);
    }
    unlink(CONFIG_FONT_UPLOAD_PATH);    /* an upload that was interrupted */
}

static bool s_skip_old_pairing;

void config_skip_old_pairing(bool skip)
{
    s_skip_old_pairing = skip;
}

/* REQ-0006: keep a config that is broken / REQ-0024: everything is stored on the card / REQ-0026: first boot with a card */
esp_err_t config_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }
    memset(&s_info, 0, sizeof(s_info));
    s_save_mode = SAVE_NORMAL;
    make_dirs();

    cJSON *root = NULL;
    char why[96] = "";
    load_result_t lr = load_file(&root, why, sizeof(why));
    const esp_err_t before = lr == LOAD_MISSING ? taken_over() : ESP_OK;
    if (before != ESP_OK) {
        int skipped = 0;
        /* if it is not known whether that was done already, neither copy old data nor give up on it */
        esp_err_t err = before == ESP_FAIL ? ESP_FAIL : flash_migrate_to_card(&s_info.migrated, &skipped, !s_skip_old_pairing);
        if (err != ESP_OK) {
            /* Tried again at the next boot. A save would end that (the card then has a config.json), so it is refused. */
            s_info.migrated = false;
            s_info.migrate_failed = true;
            s_save_mode = SAVE_REFUSED;
            ESP_LOGE(TAG, "copying the settings from the flash failed: running with default config in RAM");
            storage_io_failed("copying the settings from the flash");
            note("settings in the internal flash could not be copied to the SD card", esp_err_to_name(err));
            return install_default(false);
        }
        if (skipped) {
            char n[16];
            snprintf(n, sizeof(n), "%d", skipped);
            note("files not copied because their names differ only in upper/lower case", n);
        }
        if (s_info.migrated) {
            lr = load_file(&root, why, sizeof(why));
        }
    }
    if (lr == LOAD_NEWER) {     /* the caller has asked config_newer_format() before: the card gave another answer then */
        ESP_LOGE(TAG, "config.json: %s; left as it is", why);
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (lr != LOAD_UNREADABLE) {    /* else it is not sure that there is a config.json: decide at the next boot */
        set_taken_over();           /* the card has a config.json or the flash has none; if this fails, the next boot does it */
    }
    switch (lr) {
    case LOAD_OLD:
        store_converted(root);
        swap_in(root);
        return ESP_OK;
    case LOAD_OK:
        swap_in(root);
        return ESP_OK;
    case LOAD_UNREADABLE:
        /* The file may be fine (I/O error, no memory): do not replace it now, and keep it when the user saves. */
        s_save_mode = SAVE_KEEP_OLD;
        s_info.config_recovered = s_info.invalid_kept = true;
        ESP_LOGE(TAG, "config.json could not be read (%s): running with default config in RAM", why);
        note("config.json could not be read", why);
        storage_io_failed("reading config.json");
        return install_default(false);
    case LOAD_INVALID:
        s_info.config_recovered = true;
        s_info.bad_saved = config_same_content(CONFIG_FILE_PATH, CONFIG_BAD_PATH) ||    /* from the previous boot */
                           storage_copy_file(CONFIG_FILE_PATH, CONFIG_BAD_PATH) == ESP_OK; /* keep the last one */
        ESP_LOGW(TAG, "stored config invalid (%s); copy in %s: %s; running with default config in RAM", why, CONFIG_BAD_PATH,
                 s_info.bad_saved ? "saved" : "FAILED");
        note("config.json invalid", why);
        if (!s_info.bad_saved) {
            s_save_mode = SAVE_KEEP_OLD;    /* tried again before the first save */
            s_info.invalid_kept = true;
        }
        /* Do not write the defaults over it: a type can be missing just because its component did not start (no memory), and
         * files from before there were format numbers can hold types that this firmware does not know. Only a save by the user
         * replaces it. */
        return install_default(false);
    default:
        ESP_LOGI(TAG, "no stored config; creating default");
        break;
    }
    return install_default(true);
}

void config_storage_info(config_storage_info_t *out)
{
    *out = s_info;
}

esp_err_t config_storage_format(bool *erased)
{
    if (erased) {
        *erased = false;
    }
    ESP_LOGW(TAG, "deleting %s on request", STORAGE_DATA_DIR);
    storage_lock();
    esp_err_t err = set_taken_over();   /* first: a power failure from here on must not bring back the data in the flash */
    if (err != ESP_OK) {                /* card full? */
        storage_clear_dir(CONFIG_FONT_DIR, NULL);
        storage_clear_dir(CONFIG_ICON_DIR, NULL);
        storage_clear_dir(CONFIG_SCRIPT_DIR, NULL);
        err = set_taken_over();
    }
    if (err != ESP_OK) {
        storage_unlock();
        note("deleting the stored data failed", NULL);
        return err;
    }
    if (erased) {
        *erased = true;
    }
    err = storage_clear_dir(STORAGE_DATA_DIR, TAKEN_OVER_NAME);
    if (err != ESP_OK) {
        storage_io_failed(STORAGE_DATA_DIR);    /* go on: what could be deleted is gone, so start over in any case */
    }
    make_dirs();
    memset(&s_info, 0, sizeof(s_info));
    s_save_mode = SAVE_NORMAL;
    s_rejected = false;
    if (err != ESP_OK) {
        note("some of the stored data could not be deleted", NULL);
    }
    esp_err_t dflt = install_default(true);
    storage_unlock();
    if (err == ESP_OK) {
        err = dflt == ESP_OK && s_info.degraded ? ESP_FAIL : dflt;      /* degraded: the defaults are not on the card */
    }
    return err;
}

/* While degraded, the running config is not what the card (or the flash) holds. Settings that are still in the flash
 * must not be given up by saving; a broken config.json is kept as .bad if possible (REQ-0006), one of an older format always. */
static esp_err_t keep_old_before_save(char *err, size_t err_len)
{
    if (s_save_mode == SAVE_REFUSED) {
        SET_ERR("the settings in the internal flash are not on the SD card yet; restart the device to try again, "
                "or delete all stored data to start over");
        return ESP_ERR_INVALID_STATE;
    }
    if (s_save_mode == SAVE_KEEP_FORMAT) {      /* here it is known that the file is good, so it is not given up */
        if (keep_format_file() != ESP_OK) {
            SET_ERR("config.json (format %d) could not be copied to config.json.format-%d (SD card full?); free some space and "
                    "save again, or delete all stored data to start over", s_file_format, s_file_format);
            return ESP_ERR_INVALID_STATE;
        }
        s_save_mode = SAVE_NORMAL;
    }
    if (s_save_mode == SAVE_KEEP_OLD) {
        storage_recover_dir(STORAGE_DATA_DIR);      /* the version to keep may still wait in config.json.tmp */
        if (storage_interrupted(CONFIG_FILE_PATH)) {
            storage_io_failed("finishing config.json");
            SET_ERR("config.json.tmp on the SD card holds the only complete settings and cannot be written to config.json "
                    "(card full?); free some space and save again, or delete all stored data to start over");
            return ESP_ERR_INVALID_STATE;
        }
        esp_err_t r = storage_copy_file(CONFIG_FILE_PATH, CONFIG_BAD_PATH);
        if (r == ESP_OK || r == ESP_ERR_NOT_FOUND) {
            s_info.bad_saved = r == ESP_OK;
            s_info.config_recovered = r == ESP_OK;      /* not found: there was nothing to lose */
            s_info.invalid_kept = false;
            s_save_mode = SAVE_NORMAL;
        } else {        /* the owner's decision: the save goes ahead, the Web UI has warned about it */
            storage_io_failed("keeping the old config.json");
            ESP_LOGW(TAG, "the old config.json cannot be kept as %s: overwriting it", CONFIG_BAD_PATH);
        }
    }
    return ESP_OK;
}

static int history_keep(const cJSON *root)
{
    const cJSON *h = cJSON_GetObjectItem(root, "history");
    return cJSON_IsNumber(h) ? (int)h->valuedouble : CONFIG_HISTORY_DEFAULT;
}

/* Save `text`, the serialised `j`, and park the version it replaces in the history. */
static esp_err_t save_version(const char *text, const cJSON *j, time_t now, char *err, size_t err_len)
{
    s_info.history_failed = false;
    if (s_info.unchanged) {
        return ESP_OK;      /* "save" without a change: do not push a real version out of the history */
    }
    /* else config.json is not a version to go back to */
    const bool to_history = ((s_save_mode != SAVE_KEEP_OLD && !s_info.degraded) || s_rejected) &&
                            !storage_interrupted(CONFIG_FILE_PATH);
    esp_err_t r = keep_old_before_save(err, err_len);
    if (r != ESP_OK) {
        return r;
    }
    int keep = history_keep(j);
    uint32_t id = 0;
    if (keep > 0 && to_history) {
        esp_err_t e = config_history_add(CONFIG_HISTORY_DIR, CONFIG_FILE_PATH, &id);
        if (e != ESP_OK && e != ESP_ERR_NOT_FOUND) {
            /* The new settings matter more than the old ones: go on (if the card is gone, the save fails as well). */
            ESP_LOGW(TAG, "previous config not added to the history: %s", esp_err_to_name(e));
            s_info.history_failed = true;
        }
    }
    r = save_text(text);
    if (r != ESP_OK) {
        SET_ERR("saving to the SD card failed");
        char path[STORAGE_PATH_MAX];
        /* normally config.json is unchanged and must not be in the history as well; if it was interrupted half-way, the save
         * is finished at the next boot */
        if (id && !storage_interrupted(CONFIG_FILE_PATH) &&
            config_history_path(CONFIG_HISTORY_DIR, id, path, sizeof(path))) {
            unlink(path);
        }
        return r;
    }
    if (now > 0) {
        const struct utimbuf t = { .actime = now, .modtime = now };
        utime(CONFIG_FILE_PATH, &t);
    }
    config_history_prune(CONFIG_HISTORY_DIR, keep);
    return ESP_OK;
}

/* Takes ownership of j. */
static esp_err_t set_from_json(cJSON *j, time_t now, char *err, size_t err_len)
{
    if (config_check(j, err, err_len) != ESP_OK) {      /* may come from a version or a backup of an older format */
        cJSON_Delete(j);
        return ESP_ERR_INVALID_ARG;
    }
    storage_lock();     /* two saves at once must not take the same history number */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_info.unchanged = config_stamp_saved(j, s_info.degraded || s_info.convert_failed ? NULL : s_root, now);
    xSemaphoreGive(s_lock);
    char *t = cJSON_PrintUnformatted(j);
    esp_err_t r = ESP_ERR_NO_MEM;
    if (t) {
        r = check_size(j, strlen(t), err, err_len);     /* the next boot would refuse it */
        r = r == ESP_OK ? save_version(t, j, now, err, err_len) : r;
    }
    storage_unlock();
    free(t);
    if (r != ESP_OK) {
        cJSON_Delete(j);
        return r;
    }
    s_info.degraded = s_info.convert_failed = false;
    s_rejected = false;
    if (s_save_mode == SAVE_KEEP_OLD) {
        s_save_mode = SAVE_NORMAL;      /* replaced: never copy the new config.json to .bad */
        s_info.invalid_kept = false;
        note("the old config.json was overwritten by the save", "it could not be copied to .bad");
    }
    swap_in(j);
    return ESP_OK;
}

esp_err_t config_set_from_text(const char *text, time_t now, char *err, size_t err_len)
{
    cJSON *j = config_json_parse_limited(text, err, err_len);
    return j ? set_from_json(j, now, err, err_len) : ESP_ERR_INVALID_ARG;
}

esp_err_t config_check_text(const char *text, char *err, size_t err_len)
{
    cJSON *j = config_json_parse_limited(text, err, err_len);
    esp_err_t r = j ? config_check(j, err, err_len) : ESP_ERR_INVALID_ARG;
    char *t = r == ESP_OK ? cJSON_PrintUnformatted(j) : NULL;
    if (r == ESP_OK) {
        r = t ? check_size(j, strlen(t), err, err_len) : ESP_ERR_NO_MEM;
    }
    free(t);
    cJSON_Delete(j);
    return r;
}

esp_err_t config_prepare_save(char *err, size_t err_len)
{
    storage_lock();
    esp_err_t r = keep_old_before_save(err, err_len);
    storage_unlock();
    return r;
}

/* ---------------------------------------------------------------- history */

int config_history_list(config_version_t *out, int max)
{
    uint32_t *ids = calloc(max > 0 ? (size_t)max : 1, sizeof(*ids));
    if (!ids) {
        return 0;
    }
    storage_lock();
    int n = config_history_ids(CONFIG_HISTORY_DIR, ids, max);
    for (int i = 0; i < n; i++) {
        char path[STORAGE_PATH_MAX];
        struct stat st;
        out[i].id = ids[i];
        bool ok = config_history_path(CONFIG_HISTORY_DIR, ids[i], path, sizeof(path)) && stat(path, &st) == 0;
        out[i].time = ok && st.st_mtime > TIME_PLAUSIBLE ? st.st_mtime : 0;
    }
    storage_unlock();
    free(ids);
    return n;
}

char *config_history_text(uint32_t id)
{
    char path[STORAGE_PATH_MAX];
    if (!config_history_path(CONFIG_HISTORY_DIR, id, path, sizeof(path))) {
        return NULL;
    }
    char *buf = malloc(CONFIG_MAX_FILE_BYTES + 1);
    storage_lock();
    FILE *f = buf ? fopen(path, "rb") : NULL;
    size_t n = f ? fread(buf, 1, CONFIG_MAX_FILE_BYTES, f) : 0;
    bool ok = f && !ferror(f) && n > 0;
    if (f) {
        fclose(f);
    }
    storage_unlock();
    if (!ok) {
        free(buf);
        return NULL;
    }
    buf[n] = 0;
    return buf;
}

/* Keep today's limit: a version or a default with a smaller one would delete the history that is being browsed. */
static void keep_history_limit(cJSON *j)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *keep = cJSON_Duplicate(cJSON_GetObjectItem(s_root, "history"), true);
    xSemaphoreGive(s_lock);
    cJSON_DeleteItemFromObject(j, "history");
    if (keep) {
        cJSON_AddItemToObject(j, "history", keep);
    }
}

/* REQ-0029: go back to a previous version */
esp_err_t config_history_restore(uint32_t id, time_t now, char *err, size_t err_len)
{
    char *text = config_history_text(id);
    if (!text) {
        SET_ERR("no such version");
        return ESP_ERR_NOT_FOUND;
    }
    cJSON *j = config_json_parse_limited(text, err, err_len);
    free(text);
    if (!j) {
        return ESP_ERR_INVALID_ARG;
    }
    if (config_check(j, err, err_len) != ESP_OK) {      /* also converts it, before the current "history" is put in */
        cJSON_Delete(j);
        return ESP_ERR_INVALID_ARG;
    }
    keep_history_limit(j);
    return set_from_json(j, now, err, err_len);
}

time_t config_saved_at(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    time_t t = config_saved_at_of(s_root);
    xSemaphoreGive(s_lock);
    return t;
}

/* Same path as PUT /api/config: a failed save is reported and leaves the current config untouched, unlike install_default(). */
esp_err_t config_reset_to_default(time_t now, char *err, size_t err_len)
{
    cJSON *j = numbered_default();
    if (!j) {
        SET_ERR("out of memory");
        return ESP_ERR_NO_MEM;
    }
    keep_history_limit(j);
    return set_from_json(j, now, err, err_len);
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
        /* Runtime only: not persisted. */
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

int config_haptic_pattern(void)
{
    int pattern = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const cJSON *h = cJSON_GetObjectItem(s_root, "haptic");
    /* default on: only an explicit "enabled": false turns it off */
    if (!cJSON_IsFalse(cJSON_GetObjectItem(h, "enabled"))) {
        const cJSON *st = cJSON_GetObjectItem(h, "strength");
        const char *s = cJSON_IsString(st) ? st->valuestring : "short";
        pattern = strcmp(s, "long") == 0 ? 15 : strcmp(s, "medium") == 0 ? 10 : 1;
    }
    xSemaphoreGive(s_lock);
    return pattern;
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
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int rp = page < 0 ? s_active_page : page;
    const key_overlay_t *ov = (s_kov && rp >= 0 && rp < CONFIG_MAX_PAGES && key_index >= 0 && key_index <= CONFIG_MAX_KEY_INDEX)
                                  ? &KOV(rp, key_index) : NULL;
    config_key_from_json(find_idx(cJSON_GetObjectItem(page_at(page), "keys"), key_index), out);
    config_key_apply_overlay(ov, out);
    xSemaphoreGive(s_lock);
    return out->present;
}

bool config_get_knob_display(int page, int knob_id, config_knob_disp_t *out)
{
    config_knob_disp_init(out);
    if (!config_knob_id_valid(knob_id)) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int rp = page < 0 ? s_active_page : page;
    const knob_overlay_t *ov = (s_nov && config_overlay_page_valid(rp)) ? &NOV(rp, knob_id) : NULL;
    config_knob_from_json(find_idx(cJSON_GetObjectItem(page_at(page), "knobs"), knob_id), out);
    config_knob_apply_overlay(ov, out);
    xSemaphoreGive(s_lock);
    return out->present;
}

bool config_get_knob_source(int page, int knob_id, config_knob_source_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool has = config_knob_source_from_json(find_idx(cJSON_GetObjectItem(page_at(page), "knobs"), knob_id), out);
    xSemaphoreGive(s_lock);
    return has;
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

bool config_knob_has_dial(int page, int knob_id, int *page_out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool has = cJSON_IsObject(cJSON_GetObjectItem(find_idx(cJSON_GetObjectItem(page_at(page), "knobs"), knob_id), "dial"));
    if (page_out) {
        *page_out = page < 0 ? s_active_page : page;
    }
    xSemaphoreGive(s_lock);
    return has;
}

cJSON *config_dup_knob_dial(int page, int knob_id)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *d = dup_item(cJSON_GetObjectItem(find_idx(cJSON_GetObjectItem(page_at(page), "knobs"), knob_id), "dial"));
    xSemaphoreGive(s_lock);
    return d;
}

bool config_knob_repeat_once(int page, int knob_id)
{
    bool once = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const cJSON *r = cJSON_GetObjectItem(find_idx(cJSON_GetObjectItem(page_at(page), "knobs"), knob_id), "repeat");
    if (cJSON_IsString(r)) {
        config_repeat_parse(r->valuestring, &once);
    }
    xSemaphoreGive(s_lock);
    return once;
}

int config_dup_knob_turn(int page, int knob_id, int delta, config_knob_act_t which, cJSON **acts, int max)
{
    static const char *const names[] = { "cw", "ccw", "press" };
    if (!acts || max <= 0) {
        return 0;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const cJSON *k = find_idx(cJSON_GetObjectItem(page_at(page), "knobs"), knob_id);
    bool once = false;
    const cJSON *r = cJSON_GetObjectItem(k, "repeat");
    if (cJSON_IsString(r)) {
        config_repeat_parse(r->valuestring, &once);
    }
    int n = config_knob_repeat_count(delta, once);
    if (n > max) {
        n = max;
    }
    const cJSON *a = cJSON_GetObjectItem(k, names[which]);
    for (int i = 0; i < n; i++) {
        acts[i] = dup_item(a);
    }
    xSemaphoreGive(s_lock);
    return n;
}

void config_get_button_leds(uint8_t out[CONFIG_BUTTON_COUNT][3])
{
    config_rgb_opt_t pc[CONFIG_BUTTON_COUNT] = { 0 }, ov[CONFIG_BUTTON_COUNT] = { 0 };
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const cJSON *pages = s_root ? cJSON_GetObjectItem(s_root, "pages") : NULL;
    int n = cJSON_GetArraySize(pages);
    for (int i = 0; i < CONFIG_BUTTON_COUNT && i < n; i++) {
        const cJSON *c = cJSON_GetObjectItem(cJSON_GetArrayItem(pages, i), "button_color");
        if (cJSON_IsString(c)) {
            pc[i].has = config_parse_color(c->valuestring, &pc[i].r, &pc[i].g, &pc[i].b);
        }
        if (s_btn_has[i]) {
            ov[i].has = true;
            ov[i].r = s_btn_rgb[i][0];
            ov[i].g = s_btn_rgb[i][1];
            ov[i].b = s_btn_rgb[i][2];
        }
    }
    for (int i = n; i < CONFIG_BUTTON_COUNT; i++) {   /* overlays also apply to buttons without a page */
        if (s_btn_has[i]) {
            ov[i].has = true;
            ov[i].r = s_btn_rgb[i][0];
            ov[i].g = s_btn_rgb[i][1];
            ov[i].b = s_btn_rgb[i][2];
        }
    }
    config_page_button_leds(n, s_active_page, pc, ov, out);
    xSemaphoreGive(s_lock);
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

esp_err_t config_overlay_key_state(int page, int key_index, config_key_state_t state, const char *text)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    key_overlay_t *o = overlay_slot(page, key_index);
    if (o) {
        o->has_state = true;
        o->state = (uint8_t)state;
        snprintf(o->state_text, sizeof(o->state_text), "%s", text ? text : "");
    }
    xSemaphoreGive(s_lock);
    return o ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static knob_overlay_t *knob_slot(int page, int knob_id)  /* s_lock held */
{
    if (page < 0) {
        page = s_active_page;
    }
    if (!config_overlay_page_valid(page) || !config_knob_id_valid(knob_id)) {
        return NULL;
    }
    if (!s_nov) {
        s_nov = calloc(CONFIG_MAX_PAGES * KNOB_SLOTS, sizeof(knob_overlay_t));
        if (!s_nov) {
            return NULL;
        }
    }
    return &NOV(page, knob_id);
}

esp_err_t config_overlay_knob_label(int page, int knob_id, const config_knob_label_ov_t *ov)
{
    if (!config_knob_label_valid(ov)) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    knob_overlay_t *o = knob_slot(page, knob_id);
    if (o) {
        config_knob_overlay_set_label(o, ov);
    }
    xSemaphoreGive(s_lock);
    return o ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t config_overlay_knob_value(int page, int knob_id, double value, double vmin, double vmax)
{
    if (!config_knob_value_valid(value, vmin, vmax)) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    knob_overlay_t *o = knob_slot(page, knob_id);
    if (o) {
        config_knob_overlay_set_value(o, value, vmin, vmax);
    }
    xSemaphoreGive(s_lock);
    return o ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t config_overlay_knob_show(int page, int knob_id, const char *label, bool has_value, double value, double vmin, double vmax)
{
    if ((label && strlen(label) > 47) || (has_value && !config_knob_value_valid(value, vmin, vmax))) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    knob_overlay_t *o = knob_slot(page, knob_id);
    if (o) {
        config_knob_overlay_show(o, label, has_value, value, vmin, vmax);
    }
    xSemaphoreGive(s_lock);
    return o ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t config_overlay_knob_reset(int page, int knob_id)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    knob_overlay_t *o = knob_slot(page, knob_id);
    if (o) {
        memset(o, 0, sizeof(*o));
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

esp_err_t config_overlay_notify_cleared(void)
{
    return esp_event_post(CONFIG_EVENT, CONFIG_EVT_OVERLAY_CLEARED, NULL, 0, 0);
}

esp_err_t config_overlay_clear(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_kov) {
        memset(s_kov, 0, CONFIG_MAX_PAGES * (CONFIG_MAX_KEY_INDEX + 1) * sizeof(key_overlay_t));
    }
    if (s_nov) {
        memset(s_nov, 0, CONFIG_MAX_PAGES * KNOB_SLOTS * sizeof(knob_overlay_t));
    }
    memset(s_btn_has, 0, sizeof(s_btn_has));
    s_bright_ov = -1;
    xSemaphoreGive(s_lock);
    return config_overlay_notify_cleared();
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
