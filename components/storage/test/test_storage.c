#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "test_fat.h"
#include "sd_message.h"
#include "storage.h"

static int s_fail, s_checks;
#define CHECK(cond) do { s_checks++; if (!(cond)) { s_fail++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#define N (SD_MESSAGE_KEY_SIZE * SD_MESSAGE_KEY_SIZE)
#define FRAME 5   /* px that the frame of the device covers on every side of a key */

static int lit(sd_message_t message, int index, int cols, int rows)
{
    static uint16_t px[N + 2];
    memset(px, 0x5a, sizeof(px));
    sd_message_render_key(message, index, cols, rows, px + 1);
    CHECK(px[0] == 0x5a5a && px[N + 1] == 0x5a5a);   /* stays inside the 90x90 buffer */
    int n = 0;
    for (int i = 1; i <= N; i++) {
        CHECK(px[i] == 0 || px[i] == 0xffff);
        const int x = (i - 1) % SD_MESSAGE_KEY_SIZE, y = (i - 1) / SD_MESSAGE_KEY_SIZE, last = SD_MESSAGE_KEY_SIZE - FRAME;
        CHECK(px[i] == 0 || (x >= FRAME && x < last && y >= FRAME && y < last));
        n += px[i] != 0;
    }
    return n;
}

/* REQ-0023, REQ-0051: which keys carry text, on the Live (4x3) and the Live S (5x3) */
static void test_sd_message(void)
{
    for (int i = 0; i < 12; i++) {
        CHECK((lit(SD_MESSAGE_NO_CARD, i, 4, 3) > 0) == (i / 4 == 1));
        CHECK((lit(SD_MESSAGE_UNREADABLE, i, 4, 3) > 0) == (i / 4 >= 1));
        CHECK((lit(SD_MESSAGE_OLD_FIRMWARE, i, 4, 3) > 0) == (i / 4 == 1));
        CHECK(lit((sd_message_t)99, i, 4, 3) == 0);
    }
    for (int i = 0; i < 15; i++) {
        CHECK((lit(SD_MESSAGE_NO_CARD, i, 5, 3) > 0) == (i / 5 == 1 && i % 5 < 4));
    }
    CHECK(lit(SD_MESSAGE_NO_CARD, -1, 4, 3) == 0);
    CHECK(lit(SD_MESSAGE_NO_CARD, 12, 4, 3) == 0);
    CHECK(lit(SD_MESSAGE_NO_CARD, 0, 3, 3) == 0);       /* a grid that cannot hold the text */
    CHECK(lit(SD_MESSAGE_UNREADABLE, 0, 4, 1) == 0);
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

static int s_syncs_left = -1;       /* -1: unlimited; 0: the card does not store data any more (broken, full) */
static uint64_t s_free = 1ULL << 30;

uint64_t storage_free_bytes(void) { return s_free; }

static const char *s_unopenable;    /* end of the path of a file that cannot be opened for writing */

static const char *s_half_open;     /* ... or is emptied, and then not opened */
static bool s_partial;              /* the next write that fails leaves a part, which cannot be emptied until the file is opened again */
static const char *s_stuck;         /* ... and the file with this end of the path cannot be opened again */
static bool s_file_error;

FILE *fat_fopen(const char *path, const char *mode)
{
    if (s_half_open && mode[0] != 'r' && strcmp(path + strlen(path) - strlen(s_half_open), s_half_open) == 0) {
        CHECK(truncate(path, 0) == 0);
        return NULL;
    }
    size_t n = s_unopenable ? strlen(s_unopenable) : 0;
    if (n && mode[0] != 'r' && strcmp(path + strlen(path) - n, s_unopenable) == 0) {
        return NULL;
    }
    return mode[0] == 'r' || powered() ? fopen(path, mode) : NULL;
}

int fat_ftruncate(int fd, off_t len)
{
    if (s_file_error) {
        s_file_error = false;
        return -1;
    }
    return powered() ? ftruncate(fd, len) : -1;
}

int fat_fsync(int fd)
{
    if (s_syncs_left == 0 || !powered()) {
        if (s_partial) {
            struct stat st;
            CHECK(fstat(fd, &st) == 0 && ftruncate(fd, st.st_size / 2) == 0);
            s_partial = false;
            s_file_error = true;
            s_unopenable = s_stuck;
            s_syncs_left = -1;
            return -1;
        }
        CHECK(ftruncate(fd, 0) == 0);       /* the directory entry still says 0 bytes */
        return -1;
    }
    if (s_syncs_left > 0) {
        s_syncs_left--;
    }
    return 0;
}

static const char *s_undeletable;   /* end of the path of a file that the card does not delete */

int fat_unlink(const char *path)
{
    if (s_undeletable && strcmp(path + strlen(path) - strlen(s_undeletable), s_undeletable) == 0) {
        errno = EIO;
        return -1;
    }
    if (!powered()) {
        errno = EIO;
        return -1;
    }
    return unlink(path);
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
    /* a save that was reported as failed must not appear at the next boot, also if the card does not delete a.tmp */
    s_undeletable = "a.tmp";
    for (int i = 0; i < 2; i++) {
        s_unopenable = i ? "/a" : NULL;
        s_free = i ? 1ULL << 30 : 1000;
        CHECK(storage_write_file(at("a"), "longer", 6) == ESP_FAIL && has("a", "three") && has("a.tmp", ""));
    }
    s_unopenable = NULL;
    /* the card fails while a.tmp is written: a part of it must not replace the old version either */
    CHECK(storage_write_file(at("b"), "other!", 6) == ESP_OK);
    for (int i = 0; i < 2; i++) {
        s_syncs_left = 0;
        s_partial = true;
        CHECK((i ? storage_copy_file(at("b"), at("a")) : storage_write_file(at("a"), "longer", 6)) == ESP_FAIL && has("a", "three") && has("a.tmp", ""));
    }
    s_undeletable = NULL;
    storage_recover_dir(s_dir);
    CHECK(has("a", "three") && has("a.tmp", NULL));

    /* opening the file fails after it was emptied: the new version is the only one, and is kept */
    s_half_open = "/a";
    CHECK(storage_write_file(at("a"), "longer", 6) == ESP_FAIL && storage_interrupted(at("a")));
    s_half_open = NULL;
    storage_recover_dir(s_dir);
    CHECK(has("a", "longer") && storage_write_file(at("a"), "three", 5) == ESP_OK);
    /* a part of the content that stays in the file itself must not count as a version */
    s_partial = true;
    s_syncs_left = 1;
    s_undeletable = "/a";
    CHECK(storage_write_file(at("a"), "longer", 6) == ESP_FAIL && has("a", "") && storage_interrupted(at("a")));
    s_undeletable = NULL;
    storage_recover_dir(s_dir);
    CHECK(has("a", "longer") && storage_write_file(at("a"), "three", 5) == ESP_OK);
    /* ... also of a new file whose part cannot be removed at all: the next boot completes it */
    s_partial = true;
    s_syncs_left = 1;
    s_undeletable = s_stuck = "/new";
    CHECK(storage_write_file(at("new"), "longer", 6) == ESP_FAIL && has("new", "lon") && has("new.tmp", "longer"));
    s_undeletable = s_stuck = s_unopenable = NULL;
    storage_recover_dir(s_dir);
    CHECK(has("new", "longer") && has("new.tmp", NULL));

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

/* REQ-0038: a write that failed half-way is taken back, without a moment in which neither version is complete */
static void test_undo(void)
{
    bool undone = false, finished = false;
    for (int ops = -1; ops < 6; ops++) {
        put("u", "old");
        put("u.kept", "old");
        s_syncs_left = 1;                       /* u.tmp is complete, u is not */
        CHECK(storage_write_file(at("u"), "new", 3) == ESP_FAIL && storage_interrupted(at("u")));
        s_syncs_left = -1;
        s_ops_left = ops;
        const bool ok = storage_undo_write(at("u"), at("u.kept")) == ESP_OK;
        s_ops_left = -1;
        CHECK(ops >= 0 || (ok && has("u", "old") && has("u.tmp", NULL)));
        CHECK(!ok || !storage_interrupted(at("u")));
        CHECK(ok || storage_interrupted(at("u")) || !has("u.tmp", NULL));
        storage_recover_dir(s_dir);
        CHECK((has("u", "old") || has("u", "new")) && has("u.tmp", NULL) && has("u.kept", "old"));
        undone |= ops >= 0 && has("u", "old");
        finished |= has("u", "new");
    }
    CHECK(undone && finished);
    /* a u.tmp that cannot be deleted must not bring the new version back: it is emptied. If that fails too, say so. */
    for (int ops = 4; ops >= 2; ops -= 2) {        /* open and sync u; open and sync u.tmp */
        put("u", "old");
        s_syncs_left = 1;
        CHECK(storage_write_file(at("u"), "new", 3) == ESP_FAIL && storage_interrupted(at("u")));
        s_undeletable = "u.tmp";
        s_ops_left = ops;
        s_syncs_left = -1;
        const bool ok = storage_undo_write(at("u"), at("u.kept")) == ESP_OK;
        s_undeletable = NULL;
        s_ops_left = -1;
        CHECK(ok == (ops == 4) && has("u", "old"));
        storage_recover_dir(s_dir);
        CHECK(has("u", ok ? "old" : "new") && has("u.tmp", NULL));
    }
    /* without the old version nothing is given up; if nothing was interrupted, nothing is done */
    s_syncs_left = 1;
    CHECK(storage_write_file(at("u"), "more", 4) == ESP_FAIL);
    s_syncs_left = -1;
    CHECK(storage_undo_write(at("u"), at("gone")) == ESP_FAIL && has("u.tmp", "more"));
    put("empty", "");
    CHECK(storage_undo_write(at("u"), at("empty")) == ESP_FAIL && has("u.tmp", "more"));
    storage_recover_dir(s_dir);
    CHECK(has("u", "more") && storage_undo_write(at("u"), at("u.kept")) == ESP_OK && has("u", "more"));
    char big[STORAGE_PATH_MAX + 1];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = 0;
    CHECK(storage_undo_write(big, at("u")) == ESP_ERR_INVALID_ARG && s_lock_depth == 0);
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
    test_undo();
    test_copy_remove();
    CHECK(storage_remove_tree(s_dir) == ESP_OK);
    printf("storage tests: %d checks, %d failed\n", s_checks, s_fail);
    return s_fail ? EXIT_FAILURE : EXIT_SUCCESS;
}
