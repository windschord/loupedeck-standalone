/* Flashing a firmware again must not replace the settings on the card (REQ-0006, REQ-0024, REQ-0037, REQ-0038, REQ-0051): config.c at
 * boot, with the card as a temporary folder. "Another firmware" is one whose action validator accepts other types. The script store is here for the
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
static int g_syncs, g_bad_first, g_bad_last;    /* the card does not store the files written as number first..last from now on */
int fsync(int fd)
{
    (void)fd;
    g_syncs++;
    return g_syncs >= g_bad_first && g_syncs <= g_bad_last ? -1 : 0;
}

static void bad_card(int first, int last)
{
    g_syncs = 0;
    g_bad_first = first;
    g_bad_last = last;
}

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
    static char b[4][CONFIG_MAX_FILE_BYTES + 1];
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
    s_format = 1;
    s_steps = config_steps;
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

/* ---- other formats. Format 2 calls the pages "Two ...", 3 has only another number. */
static bool to_2(cJSON *root)
{
    cJSON *n = cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(root, "pages"), 0), "name");
    char b[32];
    snprintf(b, sizeof(b), "Two %s", cJSON_IsString(n) ? n->valuestring : "?");
    return cJSON_IsString(n) && cJSON_SetValuestring(n, b);
}
static const config_step_t STEPS[] = { NULL, to_2, NULL };
#define KEPT(n) CONFIG_FILE_PATH ".format-" #n

static void firmware(int format)
{
    s_format = format;
    s_steps = STEPS;
}

static bool stored_format(int n)
{
    cJSON *j = cJSON_Parse(slurp(CONFIG_FILE_PATH));
    const bool ok = j && config_format_of(j) == n;
    cJSON_Delete(j);
    return ok;
}

/* The files of all firmware so far have no number: they are format 1, used as they are and not rewritten at boot */
static void test_no_number(void)
{
    char err[96];
    new_card();
    boot();
    CHECK(stored_format(1) && strstr(slurp(CONFIG_FILE_PATH), "\"format\":1"));       /* what is written has one */
    put(CONFIG_FILE_PATH, MINE);
    boot();
    CHECK(running("Mine") && !s_info.degraded && !s_info.converted_from && holds(CONFIG_FILE_PATH, MINE));
    char *t = config_to_text();
    CHECK(config_set_from_text(t, 5, err, sizeof(err)) == ESP_OK && s_info.unchanged && holds(CONFIG_FILE_PATH, MINE));
    CHECK(config_set_from_text(MINE, 5, err, sizeof(err)) == ESP_OK && s_info.unchanged);      /* a client without numbers */
    free(t);
    CHECK(config_set_from_text(NEXT, 0, err, sizeof(err)) == ESP_OK && strstr(slurp(CONFIG_FILE_PATH), "\"format\":1"));
}

static void test_older_format(void)
{
    char err[96];
    config_version_t v[4];
    new_card();
    boot();
    put(CONFIG_FILE_PATH, MINE);
    const struct utimbuf when = { 1766366000, 1766366000 };
    CHECK(utime(CONFIG_FILE_PATH, &when) == 0);
    firmware(3);
    boot();
    struct stat st;
    CHECK(running("Two Mine") && !s_info.degraded && s_info.converted_from == 1 && !s_info.convert_failed);
    CHECK(holds(KEPT(1), MINE) && stored_format(3) && holds(CONFIG_BAD_PATH, NULL));
    CHECK(stat(CONFIG_FILE_PATH, &st) == 0 && st.st_mtime == when.modtime);
    put(CONFIG_FILE_PATH, MINE);                /* power failure after the copy, before the converted file: once more */
    boot();
    CHECK(running("Two Mine") && s_info.converted_from == 1 && holds(KEPT(1), MINE) && stored_format(3));
    boot();                                     /* once only */
    CHECK(running("Two Mine") && s_info.converted_from == 0);
    /* a backup or version of the old format is converted as well, one that is too new is refused */
    CHECK(config_set_from_text(NEXT, 0, err, sizeof(err)) == ESP_OK && running("Two Next") && stored_format(3));
    CHECK(config_set_from_text("{\"format\":4,\"pages\":[{\"name\":\"X\"}]}", 0, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(strstr(err, "newer") && running("Two Next"));
    put(CONFIG_HISTORY_DIR "/000009.json", MINE);
    CHECK(config_history_restore(9, 0, err, sizeof(err)) == ESP_OK && running("Two Mine") && stored_format(3));
    CHECK(config_history_list(v, 4) == 3);
}

/* The converted settings cannot be stored: they are used all the same, and the file stays until it was kept */
static void test_convert_not_stored(void)
{
    char err[200];
    new_card();
    boot();
    put(CONFIG_FILE_PATH, MINE);
    firmware(2);
    CHECK(mkdir(KEPT(1), 0755) == 0);
    boot();
    CHECK(running("Two Mine") && !s_info.degraded && s_info.converted_from == 1 && s_info.convert_failed);
    CHECK(holds(CONFIG_FILE_PATH, MINE));
    CHECK(config_set_from_text(NEXT, 0, err, sizeof(err)) == ESP_ERR_INVALID_STATE && holds(CONFIG_FILE_PATH, MINE));
    CHECK(rmdir(KEPT(1)) == 0);
    char *t = config_to_text();                 /* saved without a change: now it is written */
    CHECK(config_set_from_text(t, 0, err, sizeof(err)) == ESP_OK && !s_info.unchanged && !s_info.convert_failed);
    free(t);
    CHECK(stored_format(2) && holds(KEPT(1), MINE));

    new_card();
    boot();
    put(CONFIG_FILE_PATH, MINE);
    firmware(2);
    char *big = malloc(CONFIG_MAX_BYTES + 1);       /* does not fit any more after the conversion */
    int n = snprintf(big, CONFIG_MAX_BYTES + 1, "{\"pages\":[{\"name\":\"Mine\"}],\"x\":\"");
    memset(big + n, 'x', (size_t)(CONFIG_MAX_BYTES - n - 2));
    strcpy(big + CONFIG_MAX_BYTES - 2, "\"}");
    put(CONFIG_FILE_PATH, big);
    put(STORAGE_DATA_DIR "/copy", big);
    free(big);
    boot();
    CHECK(running("Two Mine") && s_info.convert_failed);
    CHECK(config_same_content(CONFIG_FILE_PATH, STORAGE_DATA_DIR "/copy") && config_same_content(KEPT(1), STORAGE_DATA_DIR "/copy"));
}

static bool boot_refused(int format)
{
    cJSON_Delete(s_root);
    s_root = NULL;
    free(s_lock);
    s_lock = NULL;
    return config_newer_format() == format && config_init() == ESP_ERR_NOT_SUPPORTED && !s_root;
}

/* The card fails while config.json is overwritten with the converted settings: the old file comes back and is converted again.
 * Files written: .format-1.tmp, .format-1, config.json.tmp, config.json (fails), and config.json with the old content. */
static void test_convert_interrupted(void)
{
    char err[200];
    new_card();
    boot();
    put(CONFIG_FILE_PATH, MINE);
    const struct utimbuf when = { 1766366000, 1766366000 };
    CHECK(utime(CONFIG_FILE_PATH, &when) == 0);
    firmware(2);
    bad_card(4, 4);
    boot();
    struct stat st;
    CHECK(stat(CONFIG_FILE_PATH, &st) == 0 && st.st_mtime == when.modtime);
    CHECK(g_syncs == 5 && running("Two Mine") && s_info.converted_from == 1 && s_info.convert_failed && !s_info.degraded);
    CHECK(holds(CONFIG_FILE_PATH, MINE) && holds(CONFIG_FILE_PATH ".tmp", NULL) && holds(KEPT(1), MINE));
    bad_card(0, 0);
    boot();
    CHECK(running("Two Mine") && s_info.converted_from == 1 && !s_info.convert_failed && stored_format(2));

    /* the old file cannot be put back either: nothing is lost, the next boot finishes the converted one */
    put(CONFIG_FILE_PATH, MINE);
    CHECK(unlink(KEPT(1)) == 0);
    bad_card(4, 5);
    boot();
    CHECK(running("Two Mine") && s_info.convert_failed && holds(CONFIG_FILE_PATH, NULL) && holds(KEPT(1), MINE));
    bad_card(0, 0);
    boot();
    CHECK(running("Two Mine") && !s_info.convert_failed && !s_info.degraded && stored_format(2) && holds(KEPT(1), MINE));

    /* or a save does */
    put(CONFIG_FILE_PATH, MINE);
    CHECK(unlink(KEPT(1)) == 0);
    bad_card(4, 5);
    boot();
    bad_card(0, 0);
    CHECK(config_set_from_text(NEXT, 0, err, sizeof(err)) == ESP_OK && running("Two Next") && holds(KEPT(1), MINE));
    CHECK(!strstr(slurp(CONFIG_FILE_PATH), "Mine") && holds(CONFIG_FILE_PATH ".tmp", NULL));
}

/* `len` bytes, of which `tail` is the end */
static char *sized(size_t len, const char *tail)
{
    char *t = malloc(len + 1);
    const int n = snprintf(t, len + 1, "{\"pages\":[{\"name\":\"Mine\"}],\"x\":\"");
    memset(t + n, 'x', len - (size_t)n);
    strcpy(t + len - strlen(tail), tail);
    return t;
}

static void put_sized(const char *path, size_t len, const char *tail)
{
    char *t = sized(len, tail);
    put(path, t);
    free(t);
}

/* Settings that fit without "format", "saved_at" and "history" can be loaded, saved, exported and restored; one byte more is refused everywhere */
static void test_size_limit(void)
{
    char err[200];
    config_version_t v[4];
    new_card();
    boot();
    char *full = sized(CONFIG_MAX_BYTES, "\"}");
    put(CONFIG_FILE_PATH, full);
    boot();
    CHECK(running("Mine") && !s_info.degraded);
    char *t = config_to_text();                 /* the backup */
    CHECK(strlen(t) > CONFIG_MAX_BYTES && strlen(t) <= CONFIG_MAX_FILE_BYTES);
    CHECK(config_set_from_text(NEXT, 1766366000, err, sizeof(err)) == ESP_OK && running("Next"));
    CHECK(config_check_text(t, err, sizeof(err)) == ESP_OK && running("Next"));
    CHECK(config_set_from_text(t, 1766366000, err, sizeof(err)) == ESP_OK && running("Mine"));
    free(t);
    boot();                                     /* now the file has both */
    CHECK(running("Mine") && !s_info.degraded && strstr(slurp(CONFIG_FILE_PATH), "\"saved_at\":1766366000"));
    t = config_to_text();
    CHECK(config_set_from_text(NEXT, 1766366001, err, sizeof(err)) == ESP_OK);
    CHECK(config_history_list(v, 4) == 3 && config_history_restore(v[0].id, 1766366002, err, sizeof(err)) == ESP_OK && running("Mine"));
    CHECK(config_set_from_text(t, 0, err, sizeof(err)) == ESP_OK && running("Mine"));
    free(t);
    free(full);

    /* a version without "history" gets today's */
    put_sized(CONFIG_HISTORY_DIR "/000099.json", CONFIG_MAX_BYTES, "\"}");
    CHECK(config_set_from_text("{\"history\":100,\"pages\":[{\"name\":\"Next\"}]}", 1766366003, err, sizeof(err)) == ESP_OK);
    CHECK(config_history_restore(99, 1766366004, err, sizeof(err)) == ESP_OK && running("Mine"));
    boot();
    CHECK(running("Mine") && !s_info.degraded && strstr(slurp(CONFIG_FILE_PATH), "\"history\":100"));

    /* the conversion has the same limit */
    put_sized(CONFIG_FILE_PATH, CONFIG_MAX_BYTES + 11, "\",\"format\":2}");
    firmware(3);
    boot();
    CHECK(running("Mine") && s_info.converted_from == 2 && !s_info.convert_failed && stored_format(3));
    firmware(1);
    /* one byte more in a newer format: too new, not broken */
    put_sized(CONFIG_FILE_PATH, CONFIG_MAX_BYTES + 12, "\",\"format\":3}");
    CHECK(boot_refused(3));
    new_card();
    boot();

    static const char *const tails[] = { "\"}", "\",\"format\":1}", "\",\"saved_at\":1766366000,\"format\":1}",
                                         "\",\"history\":100,\"saved_at\":1766366000,\"format\":1}" };
    static const size_t own[] = { 0, 11, 11 + 22, 11 + 22 + 14 };
    for (size_t i = 0; i < 4; i++) {
        full = sized(CONFIG_MAX_BYTES + own[i], tails[i]);
        CHECK(config_check_text(full, err, sizeof(err)) == ESP_OK);
        put(CONFIG_FILE_PATH, full);
        boot();
        CHECK(running("Mine") && !s_info.degraded);
        free(full);
        full = sized(CONFIG_MAX_BYTES + own[i] + 1, tails[i]);
        CHECK(config_check_text(full, err, sizeof(err)) == ESP_ERR_INVALID_ARG && strstr(err, "larger"));
        CHECK(config_set_from_text(full, 1766366000, err, sizeof(err)) == ESP_ERR_INVALID_ARG && strstr(err, "larger"));
        put(CONFIG_FILE_PATH, full);
        boot();
        CHECK(running(default_page()) && s_info.config_recovered && strstr(s_info.note, "larger"));
        free(full);
    }
    CHECK(config_check_text("{", err, sizeof(err)) != ESP_OK && config_check_text("{\"pages\":[]}", err, sizeof(err)) != ESP_OK);
    CHECK(config_check_text("{\"format\":2,\"pages\":[{\"name\":\"X\"}]}", err, sizeof(err)) != ESP_OK);
}

/* A restore asks first whether the config can be replaced: the answer is that of the save, and nothing is replaced yet */
static void test_prepare(void)
{
    char err[200] = "";
    new_card();
    boot();
    put(CONFIG_FILE_PATH, MINE);
    boot();
    CHECK(config_prepare_save(err, sizeof(err)) == ESP_OK && holds(CONFIG_FILE_PATH, MINE) && running("Mine"));

    CHECK(mkdir(KEPT(1), 0755) == 0);           /* the old file cannot be kept, so the converted settings are only in RAM */
    firmware(2);
    boot();
    CHECK(config_prepare_save(err, sizeof(err)) == ESP_ERR_INVALID_STATE && strstr(err, "format-1") && holds(CONFIG_FILE_PATH, MINE));
    CHECK(rmdir(KEPT(1)) == 0);
    CHECK(config_prepare_save(err, sizeof(err)) == ESP_OK && holds(KEPT(1), MINE) && holds(CONFIG_FILE_PATH, MINE));
    CHECK(running("Two Mine") && s_info.convert_failed);        /* as before */
    CHECK(config_set_from_text(NEXT, 0, err, sizeof(err)) == ESP_OK && running("Two Next") && holds(KEPT(1), MINE));
    firmware(1);

    new_card();
    g_flash_has_old = g_flash_fails = true;
    boot();
    CHECK(config_prepare_save(err, sizeof(err)) == ESP_ERR_INVALID_STATE && holds(CONFIG_FILE_PATH, NULL));
}

/* An older firmware does not run on newer settings: it says so and changes nothing (REQ-0051) */
static void test_newer_format(void)
{
    char err[200];
    new_card();
    CHECK(config_newer_format() == 0);          /* no config.json */
    firmware(3);
    boot();
    CHECK(config_newer_format() == 0 && config_set_from_text(MINE, 0, err, sizeof(err)) == ESP_OK && config_newer_format() == 0);
    char *newer = strdup(slurp(CONFIG_FILE_PATH));
    firmware(1);
    for (int i = 0; i < 2; i++) {
        CHECK(boot_refused(3));
        CHECK(holds(CONFIG_FILE_PATH, newer) && holds(CONFIG_BAD_PATH, NULL) && holds(KEPT(3), NULL));
    }
    firmware(3);                                /* the newer one again */
    boot();
    CHECK(running("Two Mine") && !s_info.degraded && !s_info.converted_from && holds(CONFIG_FILE_PATH, newer));

    firmware(1);                                /* the newer firmware was interrupted while it saved */
    CHECK(rename(CONFIG_FILE_PATH, STORAGE_DATA_DIR "/x") == 0);
    put(CONFIG_FILE_PATH, "{\"pag");
    CHECK(rename(STORAGE_DATA_DIR "/x", CONFIG_FILE_PATH ".tmp") == 0);
    CHECK(config_newer_format() == 3 && holds(CONFIG_FILE_PATH, "{\"pag") && holds(CONFIG_FILE_PATH ".tmp", newer));
    CHECK(remove(CONFIG_FILE_PATH ".tmp") == 0);

    static const char *const no[] = { "", "{\"pag", "[3]", "{\"format\":\"9\"}", "{\"format\":1}", MINE };     /* broken or of today */
    for (size_t i = 0; i < sizeof(no) / sizeof(no[0]); i++) {
        put(CONFIG_FILE_PATH, no[i]);
        CHECK(config_newer_format() == 0);
    }
    free(newer);
}

/* Settings of a newer format that arrive while the device runs (an import, a version of the history) are refused with the way out, and
 * nothing changes (REQ-0052) */
static void test_newer_received(void)
{
    static const char newer[] = "{\"format\":3,\"pages\":[{\"name\":\"New\"}]}";
    char err[200] = "";
    new_card();
    boot();
    CHECK(config_set_from_text(MINE, 0, err, sizeof(err)) == ESP_OK);
    char *before = strdup(slurp(CONFIG_FILE_PATH));
    CHECK(config_set_from_text(newer, 0, err, sizeof(err)) == ESP_ERR_INVALID_ARG && strstr(err, "update the firmware, then load it again"));
    CHECK(running("Mine") && holds(CONFIG_FILE_PATH, before));
    put(CONFIG_HISTORY_DIR "/000099.json", newer);
    err[0] = 0;
    CHECK(config_history_restore(99, 0, err, sizeof(err)) == ESP_ERR_INVALID_ARG && strstr(err, "update the firmware, then load it again"));
    CHECK(running("Mine") && holds(CONFIG_FILE_PATH, before) && holds(CONFIG_BAD_PATH, NULL) && holds(KEPT(3), NULL));
    free(before);
}

/* A number that is none, or a file that is wrong after the conversion, is a broken file (REQ-0006) */
static void test_broken_format(void)
{
    static const char *const bad[] = { "{\"format\":\"x\",\"pages\":[{\"name\":\"Mine\"}]}", "{\"pages\":[]}" };
    for (int i = 0; i < 2; i++) {
        new_card();
        boot();
        put(CONFIG_FILE_PATH, bad[i]);
        firmware(2);
        boot();
        CHECK(running(default_page()) && s_info.degraded && s_info.config_recovered && !s_info.converted_from);
        CHECK(holds(CONFIG_FILE_PATH, bad[i]) && holds(CONFIG_BAD_PATH, bad[i]) && holds(KEPT(1), NULL));
    }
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
    test_no_number();
    test_older_format();
    test_convert_not_stored();
    test_convert_interrupted();
    test_size_limit();
    test_prepare();
    test_newer_format();
    test_newer_received();
    test_broken_format();
    test_seed_script();
    cJSON_Delete(s_root);
    free(s_lock);
    CHECK(storage_remove_tree(STORAGE_DATA_DIR) == ESP_OK && chdir("/") == 0 && rmdir(dir) == 0);
    printf("test_keep_settings: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
