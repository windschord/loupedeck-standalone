/* Flashing a firmware again must not replace the settings on the card (REQ-0037, REQ-0006, REQ-0024): config.c at boot, with the card as
 * a temporary folder. "Another firmware" is one whose action validator accepts other types. The script store is here for the
 * seeding of the test script. */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "storage.h"
#undef STORAGE_DATA_DIR
#define STORAGE_DATA_DIR "card"
#if defined(__GLIBC__)
#if !__GLIBC_PREREQ(2, 38)
static size_t strlcpy(char *d, const char *s, size_t n) { return (size_t)snprintf(d, n, "%s", s); }
#endif
#endif
#include "../config.c"
#include "../../script/script_store.c"

static int g_fail, g_checks;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

/* ---- the parts of the firmware around config.c */
static bool g_flash_has_old, g_flash_fails;
static int g_flash_reads;
esp_err_t flash_migrate_to_card(bool *found, int *skipped, bool pairing)
{
    (void)pairing;
    g_flash_reads++;
    *skipped = 0;
    *found = g_flash_has_old && !g_flash_fails;
    static const char old[] = "{\"pages\":[{\"name\":\"Flash\"}]}";
    return g_flash_fails ? ESP_FAIL : *found ? storage_write_file(CONFIG_FILE_PATH, old, sizeof(old) - 1) : ESP_OK;
}

static bool g_knows_later = true;   /* false: a firmware without the action type "later" */
static esp_err_t validator(const cJSON *a, char *err, size_t err_len)
{
    const cJSON *t = cJSON_GetObjectItem(a, "type");
    if (cJSON_IsString(t) && strcmp(t->valuestring, "later") == 0 && !g_knows_later) {
        snprintf(err, err_len, "unknown action type");
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

/* ---- helpers */
static char *slurp(const char *path)    /* static buffer; NULL: no such file */
{
    static char b[4][32768];
    static int next;
    char *p = b[next++ % 4];
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    p[fread(p, 1, sizeof(b[0]) - 1, f)] = 0;
    fclose(f);
    return p;
}

static bool holds(const char *path, const char *text)
{
    const char *s = slurp(path);
    return s && text ? strcmp(s, text) == 0 : !s && !text;
}

static void put(const char *path, const char *text)
{
    CHECK(storage_write_file(path, text, strlen(text)) == ESP_OK);
}

static void boot(void)
{
    cJSON_Delete(s_root);
    s_root = NULL;
    free(s_lock);
    config_set_action_validator(validator);
    CHECK(config_init() == ESP_OK);
}

static void new_card(void)
{
    CHECK(storage_remove_tree(STORAGE_DATA_DIR) == ESP_OK);
    g_flash_has_old = g_flash_fails = false;
    g_flash_reads = 0;
    g_knows_later = true;
}

static bool running(const char *page)       /* name of the first page of the running config */
{
    const cJSON *n = cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(s_root, "pages"), 0), "name");
    return cJSON_IsString(n) && strcmp(n->valuestring, page) == 0;
}

static const char *default_page(void)
{
    static char name[32];
    cJSON *d = make_default();
    snprintf(name, sizeof(name), "%s", cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(d, "pages"), 0), "name")->valuestring);
    cJSON_Delete(d);
    return name;
}

static const char MINE[] = "{\"pages\":[{\"name\":\"Mine\",\"keys\":[{\"index\":0,\"action\":{\"type\":\"later\"}}]}]}";
static const char NEXT[] = "{\"pages\":[{\"name\":\"Next\"}]}";

/* ---- tests */
/* REQ-0037: the same firmware again changes nothing */
static void test_flash_again(void)
{
    char err[96];
    new_card();
    boot();
    CHECK(running(default_page()) && !s_info.degraded && slurp(CONFIG_FILE_PATH));     /* empty card: the demo is stored */
    CHECK(config_set_from_text(MINE, 1766366000, err, sizeof(err)) == ESP_OK);         /* ... and changed */
    static const char *const files[] = { CONFIG_ICON_DIR "/a.png", CONFIG_FONT_PATH, CONFIG_SCRIPT_DIR "/main.be", STORAGE_DATA_DIR "/script-data.json" };
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        put(files[i], files[i]);
    }
    char *saved = strdup(slurp(CONFIG_FILE_PATH));
    g_flash_has_old = true;                     /* must not matter any more */
    for (int i = 0; i < 3; i++) {
        boot();
        CHECK(running("Mine") && holds(CONFIG_FILE_PATH, saved) && holds(CONFIG_BAD_PATH, NULL));
        CHECK(!s_info.degraded && !s_info.migrated && !s_info.config_recovered);
        for (size_t j = 0; j < sizeof(files) / sizeof(files[0]); j++) {
            CHECK(holds(files[j], files[j]));
        }
    }
    CHECK(g_flash_reads == 1);
    free(saved);
}

/* An older firmware (or one where a component did not start) does not accept the settings; then the right one is back. */
static void test_rejected(void)
{
    new_card();
    boot();
    put(CONFIG_FILE_PATH, MINE);
    g_knows_later = false;
    for (int i = 0; i < 2; i++) {
        boot();
        const struct utimbuf old = { 1000000000, 1000000000 };
        struct stat st;
        CHECK(stat(CONFIG_BAD_PATH, &st) == 0 && (st.st_mtime == old.modtime) == (i > 0));     /* written once only */
        CHECK(utime(CONFIG_BAD_PATH, &old) == 0);
        CHECK(running(default_page()));
        CHECK(s_info.degraded && s_info.config_recovered && s_info.bad_saved && !s_info.invalid_kept);
        CHECK(holds(CONFIG_FILE_PATH, MINE) && holds(CONFIG_BAD_PATH, MINE));
    }
    g_knows_later = true;
    boot();
    CHECK(running("Mine") && !s_info.degraded && !s_info.config_recovered);
    CHECK(holds(CONFIG_FILE_PATH, MINE));
}

/* Saving on the firmware that does not accept them is the only thing that replaces them; the copy stays. */
static void test_save_replaces(void)
{
    char err[96];
    new_card();
    boot();
    put(CONFIG_FILE_PATH, MINE);
    g_knows_later = false;
    boot();
    CHECK(config_set_from_text(MINE, 0, err, sizeof(err)) == ESP_ERR_INVALID_ARG && holds(CONFIG_FILE_PATH, MINE));
    CHECK(config_set_from_text(NEXT, 0, err, sizeof(err)) == ESP_OK);
    CHECK(!s_info.degraded && running("Next") && holds(CONFIG_BAD_PATH, MINE));
    boot();
    CHECK(running("Next") && !s_info.config_recovered && holds(CONFIG_BAD_PATH, MINE));
    /* REQ-0028: also in the history. This firmware refuses to go back to it, the other one does. */
    config_version_t v[4];
    CHECK(config_history_list(v, 4) == 1);
    CHECK(config_history_restore(v[0].id, 0, err, sizeof(err)) == ESP_ERR_INVALID_ARG && running("Next"));
    g_knows_later = true;
    boot();
    CHECK(config_history_restore(v[0].id, 0, err, sizeof(err)) == ESP_OK && running("Mine"));
}

/* "Back to the defaults" on a firmware that does not accept the settings */
static void test_reset(void)
{
    char err[96];
    new_card();
    boot();
    put(CONFIG_FILE_PATH, MINE);
    g_knows_later = false;
    boot();
    CHECK(config_reset_to_default(0, err, sizeof(err)) == ESP_OK && !s_info.degraded && running(default_page()));
    config_version_t v[4];
    CHECK(config_history_list(v, 4) == 1 && holds(CONFIG_BAD_PATH, MINE));
    char *kept = config_history_text(v[0].id);
    CHECK(kept && strcmp(kept, MINE) == 0);
    free(kept);
}

/* The save fails (config.json.tmp cannot be written), then works: the settings are in the history once */
static void test_save_fails(void)
{
    char err[96];
    config_version_t v[4];
    new_card();
    boot();
    put(CONFIG_FILE_PATH, MINE);
    g_knows_later = false;
    boot();
    CHECK(mkdir(CONFIG_FILE_PATH STORAGE_TMP_SUFFIX, 0755) == 0);
    CHECK(config_set_from_text(NEXT, 0, err, sizeof(err)) == ESP_FAIL);
    CHECK(s_info.degraded && holds(CONFIG_FILE_PATH, MINE) && config_history_list(v, 4) == 0);
    CHECK(rmdir(CONFIG_FILE_PATH STORAGE_TMP_SUFFIX) == 0);
    CHECK(config_set_from_text(NEXT, 0, err, sizeof(err)) == ESP_OK);
    CHECK(running("Next") && config_history_list(v, 4) == 1 && holds(CONFIG_BAD_PATH, MINE));
}

/* .bad cannot be written: nothing changes, and the save tries again */
static void test_no_copy(void)
{
    char err[96];
    new_card();
    boot();
    put(CONFIG_FILE_PATH, "{broken");
    CHECK(mkdir(CONFIG_BAD_PATH, 0755) == 0);
    boot();
    CHECK(running(default_page()) && s_info.degraded && s_info.invalid_kept && !s_info.bad_saved);
    CHECK(holds(CONFIG_FILE_PATH, "{broken"));
    CHECK(rmdir(CONFIG_BAD_PATH) == 0);
    CHECK(config_set_from_text(NEXT, 0, err, sizeof(err)) == ESP_OK);
    CHECK(holds(CONFIG_BAD_PATH, "{broken") && running("Next") && s_info.bad_saved && !s_info.invalid_kept);
    config_version_t v[4];
    CHECK(config_history_list(v, 4) == 0);      /* not a version to go back to */
}

/* REQ-0026: settings that are still in the internal flash */
static void test_from_flash(void)
{
    char err[96];
    new_card();
    g_flash_has_old = g_flash_fails = true;
    boot();
    CHECK(running(default_page()) && s_info.degraded && s_info.migrate_failed && holds(CONFIG_FILE_PATH, NULL));
    CHECK(config_set_from_text(NEXT, 0, err, sizeof(err)) == ESP_ERR_INVALID_STATE && holds(CONFIG_FILE_PATH, NULL));
    g_flash_fails = false;
    boot();
    CHECK(running("Flash") && s_info.migrated && !s_info.degraded);
}

/* CONFIG_LDP_TEST_DEFAULTS: the test script never replaces a main.be, also not one that was made from it */
static void test_seed_script(void)
{
    static const char v1[] = "# test script\nprint(1)\n", v2[] = "# test script\nprint(2)\n", mine[] = "# test script\nprint('mine')\n";
    const char *path = SCRIPT_DIR "/" SCRIPT_MAIN;
    new_card();
    boot();
    CHECK(script_store_seed(SCRIPT_MAIN, v1, strlen(v1)) == ESP_OK && holds(path, v1));
    CHECK(script_store_write(SCRIPT_MAIN, mine, strlen(mine)) == ESP_OK);
    CHECK(script_store_seed(SCRIPT_MAIN, v2, strlen(v2)) == ESP_ERR_INVALID_STATE && holds(path, mine));
    put(SCRIPT_DIR "/" SCRIPT_MAIN, "");        /* emptied on purpose */
    CHECK(script_store_seed(SCRIPT_MAIN, v2, strlen(v2)) == ESP_ERR_INVALID_STATE && holds(path, ""));
    CHECK(script_store_delete(SCRIPT_MAIN) == ESP_OK);
    FILE *f = fopen(SCRIPT_DIR "/" SCRIPT_MAIN STORAGE_TMP_SUFFIX, "wb");   /* the card failed during a save */
    CHECK(f && fputs(mine, f) >= 0 && fclose(f) == 0);
    CHECK(script_store_seed(SCRIPT_MAIN, v2, strlen(v2)) == ESP_ERR_INVALID_STATE && holds(path, NULL));
    CHECK(script_store_seed("../x.be", v2, strlen(v2)) == ESP_ERR_INVALID_ARG);
}

int main(void)
{
    char dir[] = "/tmp/keep_settings_XXXXXX";
    if (!mkdtemp(dir) || chdir(dir) != 0) {
        return 1;
    }
    test_flash_again();
    test_rejected();
    test_save_replaces();
    test_reset();
    test_save_fails();
    test_no_copy();
    test_from_flash();
    test_seed_script();
    cJSON_Delete(s_root);
    free(s_lock);
    CHECK(storage_remove_tree(STORAGE_DATA_DIR) == ESP_OK && chdir("/") == 0 && rmdir(dir) == 0);
    printf("test_keep_settings: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
