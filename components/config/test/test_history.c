/* REQ-0028: config_history.c on a temporary directory (real storage_fs.c, no cJSON) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#include "config_history.h"
#include "storage.h"

static int s_fail, s_checks;
#define CHECK(cond) do { s_checks++; if (!(cond)) { s_fail++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static char s_dir[64], s_src[96];

static void touch(const char *name)
{
    char p[STORAGE_PATH_MAX];
    snprintf(p, sizeof(p), "%s/%s", s_dir, name);
    CHECK(storage_write_file(p, "x", 1) == ESP_OK);
}

static void test_history(void)
{
    uint32_t ids[20], id = 0;
    char path[STORAGE_PATH_MAX];
    CHECK(config_history_ids("/nonexistent", ids, 20) == 0);
    CHECK(config_history_ids(s_dir, ids, 20) == 0);
    CHECK(config_history_add(s_dir, s_src, &id) == ESP_ERR_NOT_FOUND && id == 0);
    CHECK(storage_write_file(s_src, "", 0) == ESP_OK);      /* left by a save that failed half-way: not a version */
    CHECK(config_history_add(s_dir, s_src, &id) == ESP_ERR_NOT_FOUND && id == 0);

    /* the content and the time of the replaced version are kept */
    CHECK(storage_write_file(s_src, "v1", 2) == ESP_OK);
    const struct utimbuf t = { .actime = 1766366000, .modtime = 1766366000 };
    CHECK(utime(s_src, &t) == 0);
    CHECK(config_history_add(s_dir, s_src, &id) == ESP_OK && id == 1);
    CHECK(config_history_path(s_dir, 1, path, sizeof(path)));
    struct stat st;
    CHECK(stat(path, &st) == 0 && st.st_size == 2 && st.st_mtime == 1766366000);

    /* the same content again (a save interrupted after this step): no second copy; the same length is not enough */
    CHECK(config_history_add(s_dir, s_src, &id) == ESP_OK && id == 1 && config_history_ids(s_dir, ids, 20) == 1);

    for (int i = 2; i <= 12; i++) {
        char text[300];
        memset(text, 'a', sizeof(text));
        text[sizeof(text) - 1] = (char)('a' + i);
        CHECK(storage_write_file(s_src, text, sizeof(text)) == ESP_OK);
        CHECK(config_history_add(s_dir, s_src, &id) == ESP_OK && id == (uint32_t)i);
        config_history_prune(s_dir, 10);
    }
    int n = config_history_ids(s_dir, ids, 20);
    CHECK(n == 10);
    for (int i = 0; i < n; i++) {
        CHECK(ids[i] == (uint32_t)(12 - i));        /* newest first, the two oldest are gone */
    }
    CHECK(config_history_ids(s_dir, ids, 3) == 3 && ids[0] == 12 && ids[2] == 10);
    CHECK(config_history_ids(s_dir, ids, 0) == 0);

    /* files that are not versions are neither listed nor deleted */
    touch("notes.txt");
    touch("0000001.json");
    touch("000099.json.old");
    touch("00001x.json");
    touch("000000.json");
    config_history_prune(s_dir, 4);
    CHECK(config_history_ids(s_dir, ids, 20) == 4 && ids[0] == 12 && ids[3] == 9);
    config_history_prune(s_dir, 0);
    CHECK(config_history_ids(s_dir, ids, 20) == 0);
    snprintf(path, sizeof(path), "%s/notes.txt", s_dir);
    CHECK(access(path, F_OK) == 0);
    config_history_prune("/nonexistent", 0);

    /* limits */
    CHECK(!config_history_path(s_dir, 0, path, sizeof(path)));
    CHECK(!config_history_path(s_dir, 1000000, path, sizeof(path)));
    CHECK(!config_history_path(s_dir, 1, path, 10));
    touch("999999.json");
    CHECK(config_history_add(s_dir, s_src, &id) == ESP_ERR_INVALID_ARG);
}

int main(void)
{
    snprintf(s_dir, sizeof(s_dir), "/tmp/ld_history_XXXXXX");
    if (!mkdtemp(s_dir)) {
        perror("mkdtemp");
        return EXIT_FAILURE;
    }
    snprintf(s_src, sizeof(s_src), "%s.src", s_dir);
    test_history();
    unlink(s_src);
    CHECK(storage_remove_tree(s_dir) == ESP_OK);
    printf("history tests: %d checks, %d failed\n", s_checks, s_fail);
    return s_fail ? EXIT_FAILURE : EXIT_SUCCESS;
}
