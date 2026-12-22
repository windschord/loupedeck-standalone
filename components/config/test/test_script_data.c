/* REQ-0033: script-data.json at boot and while it is used (script_datafile.c compiled in, with files in a temporary folder) */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "storage.h"
#undef STORAGE_DATA_DIR
#define STORAGE_DATA_DIR "."
static bool s_added;
static void add_once(storage_autosave_t *a)     /* the firmware loads the file once per boot, this test several times */
{
    if (!s_added) {
        s_added = true;
        storage_autosave_add(a);
    }
}
#define storage_autosave_add add_once
#include "../../script/script_datafile.c"

static int g_fail, g_checks, g_logs;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

void script_log(const char *fmt, ...) { (void)fmt; g_logs++; }

static void put(const char *name, const char *text) { CHECK(storage_write_file(name, text, strlen(text)) == ESP_OK); }

static bool has(const char *name, const char *text)
{
    char b[200] = "";
    FILE *f = fopen(name, "rb");
    if (!f) {
        return text == NULL;
    }
    b[fread(b, 1, sizeof(b) - 1, f)] = 0;
    fclose(f);
    return text && strcmp(b, text) == 0;
}

static void restart(void)
{
    script_data_free(&s_data);
    storage_autosave_forget();
    s_lock = NULL;
    s_unreadable = false;
    g_logs = 0;
    if (!s_added) {
        CHECK(script_data_store("a", "1") == SCRIPT_DATA_UNREADABLE && !script_data_fetch("a"));    /* not loaded yet */
        script_data_clear();
    }
    script_data_load();
}

static bool is(const char *name, const char *json)
{
    char *v = script_data_fetch(name);
    bool ok = json ? v && strcmp(v, json) == 0 : !v;
    free(v);
    return ok;
}

int main(void)
{
    char dir[] = "/tmp/ld_sdata_XXXXXX";
    if (!mkdtemp(dir) || chdir(dir) != 0) {
        return EXIT_FAILURE;
    }
    /* no file yet, save, restart */
    restart();
    CHECK(g_logs == 0 && script_data_store("a", "1") == SCRIPT_DATA_OK && storage_autosave_run());
    CHECK(has(DATA_PATH, "{\n\"a\":1\n}\n"));
    restart();
    CHECK(g_logs == 0 && is("a", "1") && is("b", NULL));

    /* damaged: kept as .bad, starts empty, saving works */
    put(DATA_PATH, "{\"a\": 1}");
    restart();
    CHECK(g_logs == 1 && is("a", NULL) && has(DATA_BAD_PATH, "{\"a\": 1}") && has(DATA_PATH, "{\"a\": 1}"));
    CHECK(script_data_store("b", "2") == SCRIPT_DATA_OK && storage_autosave_run() && has(DATA_PATH, "{\n\"b\":2\n}\n"));
    CHECK(has(DATA_BAD_PATH, "{\"a\": 1}"));

    /* cannot be read, or damaged and cannot be copied: never replaced */
    CHECK(unlink(DATA_PATH) == 0 && mkdir(DATA_PATH, 0755) == 0);
    restart();
    CHECK(g_logs == 1 && script_data_store("b", "3") == SCRIPT_DATA_UNREADABLE && storage_autosave_run());
    CHECK(rmdir(DATA_PATH) == 0 && unlink(DATA_BAD_PATH) == 0 && mkdir(DATA_BAD_PATH, 0755) == 0);
    put(DATA_PATH, "oops");
    restart();
    CHECK(g_logs == 1 && script_data_store("b", "3") == SCRIPT_DATA_UNREADABLE && storage_autosave_run() && has(DATA_PATH, "oops"));

    /* all stored data was deleted: saving works again */
    CHECK(unlink(DATA_PATH) == 0);
    script_data_clear();
    CHECK(script_data_store("b", "3") == SCRIPT_DATA_OK && storage_autosave_run() && has(DATA_PATH, "{\n\"b\":3\n}\n"));
    script_data_clear();
    CHECK(is("b", NULL) && storage_autosave_run() && has(DATA_PATH, "{\n}\n"));

    storage_autosave_forget();
    rmdir(DATA_BAD_PATH);
    unlink(DATA_PATH);
    CHECK(chdir("/") == 0 && rmdir(dir) == 0);
    printf("test_script_data: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? EXIT_FAILURE : EXIT_SUCCESS;
}
