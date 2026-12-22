/* REQ-0032: script-data.json at boot and while it is used (the sources are compiled in, with files in a temporary folder and
 * with allocations that can be made to fail) */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "storage.h"
#undef STORAGE_DATA_DIR
#define STORAGE_DATA_DIR "."

static int g_allocs = -1;       /* that many allocations of the code under test succeed; -1: all */
static bool deny(void) { return g_allocs >= 0 && g_allocs-- == 0 && (g_allocs = 0, true); }
static void *t_malloc(size_t n) { return deny() ? NULL : malloc(n); }
static void *t_calloc(size_t a, size_t b) { return deny() ? NULL : calloc(a, b); }
#define malloc t_malloc
#define calloc t_calloc
#include "../../script/script_data.c"
#include "../../script/script_datafile.c"
#undef malloc
#undef calloc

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
    s_dirty = false;
    s_lock = NULL;
    s_unreadable = s_no_writer = s_deleted = false;
    g_logs = 0;
    script_data_load();
}

static bool is(const char *name, const char *json)
{
    char *v;
    bool ok = script_data_fetch(name, &v) == SCRIPT_DATA_OK;
    ok &= json ? v && strcmp(v, json) == 0 : !v;
    free(v);
    return ok;
}

int main(void)
{
    char dir[] = "/tmp/ld_sdata_XXXXXX";
    if (!mkdtemp(dir) || chdir(dir) != 0) {
        return EXIT_FAILURE;
    }
    CHECK(script_data_store("a", "1") == SCRIPT_DATA_UNREADABLE && is("a", NULL));    /* not loaded yet */
    script_data_clear();
    /* no file yet, save, restart */
    restart();
    CHECK(write_pending() && has(DATA_PATH, NULL));     /* nothing to write */
    CHECK(g_logs == 0 && script_data_store("a", "1") == SCRIPT_DATA_OK && write_pending());
    CHECK(has(DATA_PATH, "{\n\"a\":1\n}\n"));
    restart();
    CHECK(g_logs == 0 && is("a", "1") && is("b", NULL));

    /* the same value again: the card is not touched; a write that fails is tried again */
    put(DATA_PATH, "untouched");
    CHECK(script_data_store("a", "1") == SCRIPT_DATA_SAME && write_pending() && has(DATA_PATH, "untouched"));
    CHECK(mkdir(DATA_PATH STORAGE_TMP_SUFFIX, 0755) == 0);
    CHECK(script_data_store("a", "2") == SCRIPT_DATA_OK && !write_pending() && !write_pending() && has(DATA_PATH, "untouched"));
    CHECK(g_logs == 1);     /* reported once, not at every try */
    CHECK(rmdir(DATA_PATH STORAGE_TMP_SUFFIX) == 0 && write_pending() && has(DATA_PATH, "{\n\"a\":2\n}\n"));

    /* damaged: kept as .bad, starts empty, saving works */
    put(DATA_PATH, "{\"a\": 1}");
    restart();
    CHECK(g_logs == 1 && is("a", NULL) && has(DATA_BAD_PATH, "{\"a\": 1}") && has(DATA_PATH, "{\"a\": 1}"));
    CHECK(script_data_store("b", "2") == SCRIPT_DATA_OK && write_pending() && has(DATA_PATH, "{\n\"b\":2\n}\n"));
    CHECK(has(DATA_BAD_PATH, "{\"a\": 1}"));

    /* cannot be read, or damaged and cannot be copied: never replaced */
    CHECK(unlink(DATA_PATH) == 0 && mkdir(DATA_PATH, 0755) == 0);
    restart();
    CHECK(g_logs == 1 && script_data_store("b", "3") == SCRIPT_DATA_UNREADABLE && write_pending());
    CHECK(rmdir(DATA_PATH) == 0 && unlink(DATA_BAD_PATH) == 0 && mkdir(DATA_BAD_PATH, 0755) == 0);
    put(DATA_PATH, "oops");
    restart();
    CHECK(g_logs == 1 && script_data_store("b", "3") == SCRIPT_DATA_UNREADABLE && write_pending() && has(DATA_PATH, "oops"));

    /* all stored data was to be deleted, but this file is still there: neither the file nor its protection is given up */
    script_data_clear();
    CHECK(script_data_store("b", "3") == SCRIPT_DATA_UNREADABLE && write_pending() && has(DATA_PATH, "oops"));

    /* it was deleted: the values are gone, the script that still runs cannot bring them back, the next one can save */
    CHECK(unlink(DATA_PATH) == 0);
    script_data_clear();
    CHECK(script_data_store("b", "3") == SCRIPT_DATA_DELETED && write_pending() && has(DATA_PATH, NULL));
    script_data_new_vm();
    CHECK(script_data_store("b", "3") == SCRIPT_DATA_OK && write_pending() && has(DATA_PATH, "{\n\"b\":3\n}\n"));
    script_data_clear();
    CHECK(is("b", "3") && script_data_store("b", "4") == SCRIPT_DATA_OK);
    CHECK(unlink(DATA_PATH) == 0);
    script_data_clear();        /* also a change that was not written yet */
    CHECK(is("b", NULL) && write_pending() && has(DATA_PATH, NULL));

    /* no memory at any point of the start: the file is neither taken for damaged nor replaced */
    CHECK(rmdir(DATA_BAD_PATH) == 0);
    static const char TWO[] = "{\n\"a\":1,\n\"b\":2\n}\n";
    put(DATA_PATH, TWO);
    int n = 0;
    for (; n < 20; n++) {
        g_allocs = n;
        restart();
        g_allocs = -1;
        if (!s_unreadable) {
            break;
        }
        CHECK(g_logs == 1 && s_data.len == 0 && script_data_store("a", "3") == SCRIPT_DATA_UNREADABLE);
        CHECK(write_pending() && has(DATA_PATH, TWO) && has(DATA_BAD_PATH, NULL));
    }
    CHECK(n >= 5 && n < 20 && is("a", "1") && is("b", "2"));
    char *v;
    g_allocs = 0;
    CHECK(script_data_fetch("a", &v) == SCRIPT_DATA_NO_MEM && !v);
    CHECK(script_data_fetch("c", &v) == SCRIPT_DATA_OK && !v);
    g_allocs = -1;

    /* no writer task: the values can be read, but nothing is accepted that would not reach the card */
    g_task_result = 0;
    restart();
    g_task_result = pdPASS;
    CHECK(g_logs == 1 && is("a", "1") && script_data_store("a", "3") == SCRIPT_DATA_NO_MEM && is("a", "1"));

    script_data_free(&s_data);
    CHECK(unlink(DATA_PATH) == 0);
    CHECK(chdir("/") == 0 && rmdir(dir) == 0);
    printf("test_script_data: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? EXIT_FAILURE : EXIT_SUCCESS;
}
