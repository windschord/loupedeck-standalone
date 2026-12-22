#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "storage.h"

#define COPY_CHUNK 4096
#define FREE_MARGIN (64 * 1024)     /* the largest cluster: sizes are rounded up to it */

static long file_size(const char *path)     /* -1: not there */
{
    struct stat st;
    return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

static bool tmp_of(char *out, const char *path)
{
    int n = snprintf(out, STORAGE_PATH_MAX, "%s%s", path, STORAGE_TMP_SUFFIX);
    return n > 0 && n < STORAGE_PATH_MAX;
}

bool storage_finish(FILE *f, bool ok)
{
    ok = fflush(f) == 0 && !ferror(f) && ok;
    ok = fsync(fileno(f)) == 0 && ok;
    if (!ok && ftruncate(fileno(f), 0) != 0) {
        /* the card is gone or broken: nothing left to do */
    }
    return fclose(f) == 0 && ok;
}

/* Copy all of `from` to `to`, which is created or overwritten in place. */
static bool copy_data(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb");
    char *buf = in ? malloc(COPY_CHUNK) : NULL;
    FILE *out = buf ? fopen(to, "wb") : NULL;
    bool ok = out != NULL;
    size_t n;
    while (ok && (n = fread(buf, 1, COPY_CHUNK, in)) > 0) {
        ok = fwrite(buf, 1, n, out) == n;
    }
    ok = ok && !ferror(in);
    if (out) {
        ok = storage_finish(out, ok);
    }
    free(buf);
    if (in) {
        fclose(in);
    }
    return ok;
}

/* REQ-0024: replace a file so that a power failure never loses both versions.
 * No rename: FatFs writes the new directory entry before it removes the old one, and a power failure in between leaves two
 * names for the same clusters; deleting one of them then destroys the other. So the complete new version waits in `tmp`
 * while `path` is overwritten. FatFs stores the size of a file only when it is synced: a tmp with a size is complete
 * (storage_finish() empties the ones that are not), and storage_recover_dir() repeats the copy. */
static esp_err_t apply_tmp(const char *tmp, const char *path)
{
    const long now = file_size(path), next = file_size(tmp);
    if (next < 0) {
        return ESP_FAIL;
    }
    /* Overwriting frees the old version first, so make sure that the new one fits. An empty file holds nothing to lose. */
    if (now > 0 && next > now && storage_free_bytes() < (uint64_t)(next - now) + FREE_MARGIN) {
        unlink(tmp);
        return ESP_FAIL;
    }
    if (!copy_data(tmp, path)) {
        return ESP_FAIL;    /* keep tmp: it is the only complete version now */
    }
    unlink(tmp);            /* if this fails, the next boot copies the same content once more */
    return ESP_OK;
}

esp_err_t storage_replace(const char *path)
{
    char tmp[STORAGE_PATH_MAX];
    if (!tmp_of(tmp, path)) {
        return ESP_ERR_INVALID_ARG;
    }
    storage_lock();
    esp_err_t err = apply_tmp(tmp, path);
    storage_unlock();
    return err;
}

esp_err_t storage_write_file(const char *path, const void *data, size_t len)
{
    char tmp[STORAGE_PATH_MAX];
    if (!tmp_of(tmp, path)) {
        return ESP_ERR_INVALID_ARG;
    }
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        return ESP_FAIL;
    }
    if (!storage_finish(f, fwrite(data, 1, len, f) == len)) {
        unlink(tmp);
        return ESP_FAIL;
    }
    return storage_replace(path);
}

esp_err_t storage_copy_file(const char *from, const char *to)
{
    char tmp[STORAGE_PATH_MAX];
    if (!tmp_of(tmp, to)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (file_size(from) < 0) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    if (!copy_data(from, tmp)) {
        unlink(tmp);
        return ESP_FAIL;
    }
    return storage_replace(to);
}

/* Entry number `skip` of `dir` that ends in .tmp (the listing is started over after every change). */
static bool find_tmp(const char *dir, int skip, char *out)
{
    const size_t sl = strlen(STORAGE_TMP_SUFFIX);
    bool found = false;
    DIR *d = opendir(dir);
    if (!d) {
        return false;
    }
    struct dirent *e;
    while (!found && (e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        found = n > sl && strcmp(e->d_name + n - sl, STORAGE_TMP_SUFFIX) == 0 && skip-- == 0 &&
                snprintf(out, STORAGE_PATH_MAX, "%s/%s", dir, e->d_name) < STORAGE_PATH_MAX;
    }
    closedir(d);
    return found;
}

/* REQ-0024 */
void storage_recover_dir(const char *dir)
{
    char tmp[STORAGE_PATH_MAX], path[STORAGE_PATH_MAX];
    int skip = 0;
    while (find_tmp(dir, skip, tmp)) {
        memcpy(path, tmp, sizeof(path));
        path[strlen(path) - strlen(STORAGE_TMP_SUFFIX)] = 0;
        if (file_size(tmp) > 0) {
            apply_tmp(tmp, path);
        } else {
            unlink(tmp);        /* interrupted while it was written: `path` was not touched yet */
        }
        if (file_size(tmp) >= 0) {
            skip++;             /* could not be dealt with: leave it for the next boot */
        }
    }
}

/* Delete the entries of `dir` except `keep` (may be NULL). Goes on after a failure so that one bad entry does not leave an
 * arbitrary rest behind. */
esp_err_t storage_clear_dir(const char *dir, const char *keep)
{
    int skip = 0;               /* leading entries that stay */
    esp_err_t result = ESP_OK;
    for (;;) {
        DIR *d = opendir(dir);
        if (!d) {
            return errno == ENOENT ? result : ESP_FAIL;
        }
        char path[STORAGE_PATH_MAX];
        bool found = false, fits = true, kept = false;
        int left = skip;
        struct dirent *e;
        while (!found && (e = readdir(d)) != NULL) {
            if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0 && left-- == 0) {
                found = true;
                kept = keep && strcmp(e->d_name, keep) == 0;
                fits = snprintf(path, sizeof(path), "%s/%s", dir, e->d_name) < (int)sizeof(path);
            }
        }
        closedir(d);
        if (!found) {
            return result;
        }
        if (kept) {
            skip++;
            continue;
        }
        struct stat st;
        bool ok = fits && stat(path, &st) == 0 &&
                  (S_ISDIR(st.st_mode) ? storage_remove_tree(path) == ESP_OK : unlink(path) == 0);
        if (!ok) {
            result = ESP_FAIL;
            skip++;
        }
    }
}

esp_err_t storage_remove_tree(const char *dir)
{
    esp_err_t err = storage_clear_dir(dir, NULL);
    if (err != ESP_OK) {
        return err;
    }
    return rmdir(dir) == 0 || errno == ENOENT ? ESP_OK : ESP_FAIL;
}
