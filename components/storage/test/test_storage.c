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

void storage_io_failed(const char *what) { (void)what; }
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

static int s_syncs_left = -1;       /* -1: unlimited; 0: the card does not store data any more (broken, full) */
static uint64_t s_free = 1ULL << 30;

uint64_t storage_free_bytes(void) { return s_free; }

static const char *s_unopenable;    /* end of the path of a file that cannot be opened for writing */

FILE *fat_fopen(const char *path, const char *mode)
{
    size_t n = s_unopenable ? strlen(s_unopenable) : 0;
    if (n && mode[0] != 'r' && strcmp(path + strlen(path) - n, s_unopenable) == 0) {
        return NULL;
    }
    return mode[0] == 'r' || powered() ? fopen(path, mode) : NULL;
}

int fat_ftruncate(int fd, off_t len) { return powered() ? ftruncate(fd, len) : -1; }

int fat_fsync(int fd)
{
    if (s_syncs_left == 0 || !powered()) {
        CHECK(ftruncate(fd, 0) == 0);       /* the directory entry still says 0 bytes */
        return -1;
    }
    if (s_syncs_left > 0) {
        s_syncs_left--;
    }
    return 0;
}

static const char *s_undeletable;   /* end of the path of a read-only file */

int fat_unlink(const char *path)
{
    if (s_undeletable && strcmp(path + strlen(path) - strlen(s_undeletable), s_undeletable) == 0) {
        return -1;
    }
    return powered() ? unlink(path) : -1;
}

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

/* REQ-0024: create, replace, bad arguments, no space */
static void test_replace(void)
{
    CHECK(storage_write_file(at("a"), "one", 3) == ESP_OK && has("a", "one"));
    CHECK(storage_write_file(at("a"), "two", 3) == ESP_OK && has("a", "two") && has("a.tmp", NULL));
    CHECK(storage_write_file(at("a"), "", 0) == ESP_OK && has("a", ""));
    CHECK(storage_write_file(at("a"), "three", 5) == ESP_OK && has("a", "three"));
    CHECK(storage_write_file(at("nodir/a"), "x", 1) == ESP_FAIL);

    /* a longer version does not fit: the old one must survive; one that is not longer needs no space */
    s_free = 1000;
    CHECK(storage_write_file(at("a"), "longer", 6) == ESP_FAIL && has("a", "three") && has("a.tmp", NULL));
    CHECK(storage_write_file(at("a"), "short", 5) == ESP_OK && has("a", "short"));
    s_free = 1ULL << 30;

    /* the card fails while the temporary file is written: nothing changed */
    s_syncs_left = 0;
    CHECK(storage_write_file(at("a"), "lost", 4) == ESP_FAIL && has("a", "short") && has("a.tmp", NULL));
    /* ... and while the file itself is overwritten: the new version is complete in a.tmp, the next boot uses it */
    s_syncs_left = 1;
    CHECK(storage_write_file(at("a"), "three", 5) == ESP_FAIL && has("a", NULL) && has("a.tmp", "three"));
    /* a retry that fails as well must not destroy a.tmp; one that works keeps going */
    s_syncs_left = 0;
    CHECK(storage_interrupted(at("a")));
    CHECK(storage_write_file(at("a"), "four", 4) == ESP_FAIL && has("a.tmp", "three"));
    CHECK(storage_copy_file(at("a.tmp"), at("a")) == ESP_FAIL && has("a.tmp", "three"));
    s_syncs_left = -1;
    s_unopenable = "/a";
    CHECK(storage_write_file(at("a"), "four", 4) == ESP_FAIL && has("a.tmp", "three"));
    storage_recover_dir(s_dir);
    CHECK(has("a.tmp", "three"));
    s_unopenable = NULL;
    s_free = 0;         /* an unknown free space does not stop the recovery */
    storage_recover_dir(s_dir);
    s_free = 1ULL << 30;
    CHECK(has("a", "three") && has("a.tmp", NULL) && !storage_interrupted(at("a")));

    /* a new file that cannot be stored leaves nothing behind */
    s_syncs_left = 1;
    CHECK(storage_write_file(at("n"), "new", 3) == ESP_FAIL && has("n", NULL) && has("n.tmp", NULL));
    s_syncs_left = -1;
    s_free = 1000;
    CHECK(storage_write_file(at("n"), "new", 3) == ESP_FAIL && has("n", NULL) && has("n.tmp", NULL));
    s_free = 1ULL << 30;
    /* the card fails before the file is opened for writing: still the old version, also after the next boot */
    s_ops_left = 2;     /* open and sync a.tmp */
    CHECK(storage_write_file(at("a"), "lost", 4) == ESP_FAIL && has("a", "three"));
    s_ops_left = -1;
    s_unopenable = "/a";
    CHECK(storage_write_file(at("a"), "lost", 4) == ESP_FAIL && has("a", "three") && has("a.tmp", NULL));
    s_unopenable = NULL;

    /* delete: also what the next boot would bring back */
    put("d", "1");
    put("d.tmp", "2");
    CHECK(storage_delete(at("d")) == ESP_OK && has("d", NULL) && has("d.tmp", NULL));
    CHECK(storage_delete(at("d")) == ESP_ERR_NOT_FOUND);

    put("Lib.be", "1");
    CHECK(storage_name_clash(at("lib.be")) && !storage_name_clash(at("Lib.be")) && !storage_name_clash(at("li.be")));
    CHECK(!storage_name_clash("nodir") && !storage_name_clash(at("nodir/x")));

    /* a file the caller could not write completely is left empty */
    FILE *f = fopen(at("part"), "wb");
    CHECK(f && fwrite("abc", 1, 3, f) == 3 && !storage_finish(f, false) && has("part", ""));
    s_ops_left = 1;     /* power cut in the middle of that */
    f = fopen(at("part"), "wb");
    CHECK(f && fwrite("abc", 1, 3, f) == 3 && !storage_finish(f, false) && has("part", ""));
    s_ops_left = -1;
    f = fopen(at("part"), "wb");
    CHECK(f && fwrite("abc", 1, 3, f) == 3 && storage_finish(f, true) && has("part", "abc"));

    char big[STORAGE_PATH_MAX + 1];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = 0;
    CHECK(storage_write_file(big, "x", 1) == ESP_ERR_INVALID_ARG);
    CHECK(storage_delete(big) == ESP_ERR_INVALID_ARG && !storage_interrupted(big));
    CHECK(storage_copy_file(at("a"), big) == ESP_ERR_INVALID_ARG);
    CHECK(s_lock_depth == 0);
}

/* REQ-0024: cut the power after every possible number of file system changes, boot (also with a second power cut during the
 * recovery), look at the file */
static void test_power_cut(void)
{
    bool saw_old = false, saw_new = false;
    for (int ops = 0; ops < 9; ops++) {
        for (int again = 0; again < 7; again++) {
            put("p", "old");
            s_ops_left = ops;
            bool ok = storage_write_file(at("p"), "new", 3) == ESP_OK;
            s_ops_left = again;
            storage_recover_dir(s_dir);         /* must end without power, too */
            s_ops_left = -1;
            storage_recover_dir(s_dir);
            CHECK(has("p", "old") || has("p", "new"));
            CHECK(!ok || has("p", "new"));      /* what was reported as saved is saved */
            CHECK(has("p.tmp", NULL));
            saw_old |= has("p", "old");
            saw_new |= has("p", "new");
        }
    }
    CHECK(saw_old && saw_new);
    /* an entry that cannot be handled does not keep the others from being recovered */
    CHECK(mkdir(at("d.tmp"), 0755) == 0);
    put("q.tmp", "x");
    storage_recover_dir(s_dir);
    CHECK(has("q", "x") && has("q.tmp", NULL));
    CHECK(rmdir(at("d.tmp")) == 0);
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
    /* everything but one entry; entries that cannot be deleted do not stop the rest */
    CHECK(mkdir(at("tree"), 0755) == 0 && mkdir(at("tree/sub"), 0755) == 0);
    put("tree/keep", "k");
    put("tree/a", "1");
    put("tree/z", "2");
    s_undeletable = "/a";
    CHECK(storage_clear_dir(at("tree"), "keep") == ESP_FAIL);
    CHECK(has("tree/keep", "k") && has("tree/a", "1") && has("tree/z", NULL) && access(at("tree/sub"), F_OK) != 0);
    s_undeletable = NULL;
    CHECK(storage_clear_dir(at("tree"), "keep") == ESP_OK && has("tree/keep", "k") && has("tree/a", NULL));
    CHECK(storage_clear_dir(at("nodir"), NULL) == ESP_OK);
    CHECK(storage_remove_tree(at("tree")) == ESP_OK);
    CHECK(has("a", "three"));       /* neighbours stay */
}

/* REQ-0032, REQ-0033: files whose content changes often */
static const char *s_value;
static int s_texts;
static char *value_text(void)
{
    s_texts++;
    return s_value ? strdup(s_value) : NULL;
}

static void test_autosave(void)
{
    char path[STORAGE_PATH_MAX];
    snprintf(path, sizeof(path), "%s", at("auto"));
    static storage_autosave_t a, b;
    a = (storage_autosave_t){ .path = path, .text = value_text };
    b = (storage_autosave_t){ .path = "/nonexistent/b", .text = value_text };
    storage_autosave_add(&b);
    storage_autosave_add(&a);
    s_value = "one";
    CHECK(storage_autosave_run() && s_texts == 0 && has("auto", NULL));     /* nothing marked */
    storage_autosave_mark(&a);
    CHECK(storage_autosave_run() && s_texts == 1 && has("auto", "one"));
    CHECK(storage_autosave_run() && s_texts == 1);
    /* the same content is not written again */
    put("auto", "edited");
    storage_autosave_mark(&a);
    CHECK(storage_autosave_run() && s_texts == 2 && has("auto", "edited"));
    s_value = "two";
    storage_autosave_mark(&a);
    CHECK(storage_autosave_run() && has("auto", "two"));
    /* after deleting all data: nothing old comes back, and the same content counts as new */
    storage_autosave_mark(&a);
    storage_autosave_forget();
    CHECK(unlink(path) == 0 && storage_autosave_run() && has("auto", NULL));
    storage_autosave_mark(&a);
    CHECK(storage_autosave_run() && has("auto", "two"));
    /* failures: tried again, and one file does not stop the others */
    s_value = "three";
    storage_autosave_mark(&a);
    storage_autosave_mark(&b);
    CHECK(!storage_autosave_run() && has("auto", "three"));
    s_texts = 0;
    s_value = "four";
    storage_autosave_mark(&a);
    CHECK(storage_autosave_run() && s_texts == 1 && has("auto", "four"));   /* a is not held up by b */
    for (int i = 1; i < STORAGE_AUTOSAVE_RETRY; i++) {
        CHECK(storage_autosave_run() && s_texts == 1);
    }
    CHECK(!storage_autosave_run() && s_texts == 2);
    storage_autosave_forget();
    s_value = NULL;                 /* no memory */
    storage_autosave_mark(&a);
    CHECK(!storage_autosave_run() && has("auto", "four"));
    storage_autosave_forget();
    /* content that was read at boot */
    a.last = strdup("five");
    s_value = "five";
    storage_autosave_mark(&a);
    CHECK(storage_autosave_run() && has("auto", "four"));
    storage_autosave_forget();
    CHECK(unlink(path) == 0);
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
    test_autosave();
    CHECK(storage_remove_tree(s_dir) == ESP_OK);
    printf("storage tests: %d checks, %d failed\n", s_checks, s_fail);
    return s_fail ? EXIT_FAILURE : EXIT_SUCCESS;
}
