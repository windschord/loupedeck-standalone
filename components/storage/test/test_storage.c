#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "test_fat.h"
#include "sd_message.h"

static int s_fail, s_checks;
#define CHECK(cond) do { s_checks++; if (!(cond)) { s_fail++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#define N (SD_MESSAGE_KEY_SIZE * SD_MESSAGE_KEY_SIZE)

static int lit(storage_state_t st, int index, int cols, int rows)
{
    static uint16_t px[N + 2];
    memset(px, 0x5a, sizeof(px));
    sd_message_render_key(st, index, cols, rows, px + 1);
    CHECK(px[0] == 0x5a5a && px[N + 1] == 0x5a5a);   /* stays inside the 90x90 buffer */
    int n = 0;
    for (int i = 1; i <= N; i++) {
        CHECK(px[i] == 0 || px[i] == 0xffff);
        n += px[i] != 0;
    }
    return n;
}

/* REQ-0023: which keys carry text, on the Live (4x3) and the Live S (5x3) */
static void test_sd_message(void)
{
    for (int i = 0; i < 12; i++) {
        CHECK((lit(STORAGE_NO_CARD, i, 4, 3) > 0) == (i / 4 == 1));
        CHECK((lit(STORAGE_UNREADABLE, i, 4, 3) > 0) == (i / 4 >= 1));
        CHECK(lit(STORAGE_READY, i, 4, 3) == 0);
    }
    for (int i = 0; i < 15; i++) {
        CHECK((lit(STORAGE_NO_CARD, i, 5, 3) > 0) == (i / 5 == 1 && i % 5 < 4));
    }
    CHECK(lit(STORAGE_NO_CARD, -1, 4, 3) == 0);
    CHECK(lit(STORAGE_NO_CARD, 12, 4, 3) == 0);
    CHECK(lit(STORAGE_NO_CARD, 0, 3, 3) == 0);       /* a grid that cannot hold the text */
    CHECK(lit(STORAGE_UNREADABLE, 0, 4, 1) == 0);
}

/* ---- FAT-like file operations with a power cut ---- */

static int s_ops_left = -1;     /* -1: unlimited; 0: power is off, every further change fails */
static int s_lock_depth;

void storage_lock(void) { s_lock_depth++; }
void storage_unlock(void) { s_lock_depth--; }

static bool powered(void)
{
    if (s_ops_left == 0) {
        return false;
    }
    if (s_ops_left > 0) {
        s_ops_left--;
    }
    return true;
}

int fat_rename(const char *from, const char *to)
{
    struct stat st;
    if (stat(to, &st) == 0) {
        return -1;              /* FR_EXIST */
    }
    return powered() ? rename(from, to) : -1;
}

int fat_unlink(const char *path) { return powered() ? unlink(path) : -1; }

static char s_dir[64];

static const char *at(const char *name)
{
    static char buf[4][STORAGE_PATH_MAX];
    static int i;
    i = (i + 1) % 4;
    snprintf(buf[i], sizeof(buf[i]), "%s/%s", s_dir, name);
    return buf[i];
}

static void put(const char *name, const char *text)
{
    FILE *f = fopen(at(name), "wb");
    CHECK(f && fwrite(text, 1, strlen(text), f) == strlen(text));
    if (f) {
        fclose(f);
    }
}

static bool has(const char *name, const char *text)
{
    char buf[64] = "";
    FILE *f = fopen(at(name), "rb");
    if (!f) {
        return text == NULL;
    }
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    return text && n == strlen(text) && memcmp(buf, text, n) == 0;
}

/* REQ-0024: create, replace, move, bad arguments */
static void test_replace(void)
{
    CHECK(storage_write_file(at("a"), "one", 3) == ESP_OK && has("a", "one"));
    CHECK(storage_write_file(at("a"), "two", 3) == ESP_OK && has("a", "two"));
    CHECK(has("a.tmp", NULL) && has("a.old", NULL));
    CHECK(storage_write_file(at("nodir/a"), "x", 1) == ESP_FAIL);
    put("a.old", "stale");
    CHECK(storage_write_file(at("a"), "three", 5) == ESP_OK && has("a", "three") && has("a.old", NULL));
    /* a source that is not there: the destination survives, also through storage_replace() */
    CHECK(storage_move(at("gone"), at("a")) == ESP_FAIL && has("a", "three") && has("a.old", NULL));
    CHECK(storage_replace(at("gone"), at("a")) == ESP_FAIL && has("a", "three"));
    /* moving config.json to config.json.bad must never delete it when that fails */
    put("cfg", "broken");
    s_ops_left = 0;
    CHECK(storage_move(at("cfg"), at("cfg.bad")) == ESP_FAIL && has("cfg", "broken"));
    s_ops_left = -1;
    CHECK(storage_move(at("cfg"), at("cfg.bad")) == ESP_OK && has("cfg", NULL) && has("cfg.bad", "broken"));

    char big[STORAGE_PATH_MAX + 1];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = 0;
    CHECK(storage_write_file(big, "x", 1) == ESP_ERR_INVALID_ARG);
    CHECK(storage_move("a", big) == ESP_ERR_INVALID_ARG);
    CHECK(storage_copy_file(at("a"), big) == ESP_ERR_INVALID_ARG);
    CHECK(s_lock_depth == 0);
}

/* REQ-0024: cut the power after every possible number of file system changes, boot, look at the file */
static void test_power_cut(void)
{
    bool saw_old = false, saw_new = false;
    for (int leftover = 0; leftover < 2; leftover++) {
        for (int ops = 0; ops < 8; ops++) {
            put("p", "old");
            if (leftover) {
                put("p.old", "older");
            }
            s_ops_left = ops;
            bool ok = storage_write_file(at("p"), "new", 3) == ESP_OK;
            s_ops_left = -1;
            storage_recover_dir(s_dir);
            CHECK(has("p", "old") || has("p", "new"));
            CHECK(!ok || has("p", "new"));      /* what was reported as saved is saved */
            CHECK(has("p.old", NULL));
            saw_old |= has("p", "old");
            saw_new |= has("p", "new");
        }
    }
    CHECK(saw_old && saw_new);
    /* recovery itself without power must end */
    put("q.old", "x");
    s_ops_left = 0;
    storage_recover_dir(s_dir);
    s_ops_left = -1;
    CHECK(has("q.old", "x") && has("q", NULL));
    storage_recover_dir(s_dir);
    CHECK(has("q", "x"));
    storage_recover_dir(at("nodir"));
}

/* REQ-0026 / REQ-0024: copy a file, delete the data directory */
static void test_copy_remove(void)
{
    static char big[10000];
    for (size_t i = 0; i < sizeof(big); i++) {
        big[i] = (char)(i * 7);
    }
    CHECK(storage_write_file(at("big"), big, sizeof(big)) == ESP_OK);
    CHECK(storage_copy_file(at("big"), at("copy")) == ESP_OK);
    static char back[sizeof(big) + 1];
    FILE *f = fopen(at("copy"), "rb");
    CHECK(f && fread(back, 1, sizeof(back), f) == sizeof(big) && memcmp(back, big, sizeof(big)) == 0);
    if (f) {
        fclose(f);
    }
    CHECK(storage_copy_file(at("gone"), at("copy2")) == ESP_ERR_NOT_FOUND && has("copy2", NULL));
    CHECK(storage_copy_file(at("big"), at("nodir/copy")) == ESP_FAIL);

    CHECK(mkdir(at("tree"), 0755) == 0 && mkdir(at("tree/sub"), 0755) == 0);
    put("tree/a", "1");
    put("tree/sub/b", "2");
    put("tree/sub/c", "3");
    s_ops_left = 1;
    CHECK(storage_remove_tree(at("tree")) == ESP_FAIL);
    s_ops_left = -1;
    CHECK(storage_remove_tree(at("tree")) == ESP_OK && access(at("tree"), F_OK) != 0);
    CHECK(storage_remove_tree(at("tree")) == ESP_OK);
    CHECK(has("a", "three"));       /* neighbours stay */
}

int main(void)
{
    test_sd_message();
    snprintf(s_dir, sizeof(s_dir), "/tmp/ld_storage_XXXXXX");
    if (!mkdtemp(s_dir)) {
        perror("mkdtemp");
        return EXIT_FAILURE;
    }
    test_replace();
    test_power_cut();
    test_copy_remove();
    CHECK(storage_remove_tree(s_dir) == ESP_OK);
    printf("storage tests: %d checks, %d failed\n", s_checks, s_fail);
    return s_fail ? EXIT_FAILURE : EXIT_SUCCESS;
}
