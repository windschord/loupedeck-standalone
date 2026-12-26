#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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
    ok = ok && fflush(f) == 0 && !ferror(f) && fsync(fileno(f)) == 0;
    if (!ok) {
        /* never sync a part of the content: its size would make it look complete. fflush() so that fclose() has nothing left
         * to write after ftruncate(); if it fails, Picolibc drops the buffer (there is no __fpurge()) */
        fflush(f);
        if (ftruncate(fileno(f), 0) != 0) {
            /* the card is gone or broken: nothing left to do */
        }
    }
    return fclose(f) == 0 && ok;
}

/* Copy all of `from` to `to`, which is created or overwritten in place. *touched: `to` is not what it was. */
static bool copy_data(const char *from, const char *to, bool *touched)
{
    FILE *in = fopen(from, "rb");
    char *buf = in ? malloc(COPY_CHUNK) : NULL;
    FILE *out = buf ? fopen(to, "wb") : NULL;
    bool ok = out != NULL;
    *touched = ok;
    size_t n;
    while (ok && (n = fread(buf, 1, COPY_CHUNK, in)) > 0) {
        ok = fwrite(buf, 1, n, out) == n;
    }
    ok = ok && feof(in);        /* not only !ferror(): without memory for its buffer, Picolibc's fread() just returns 0 */
    if (out) {
        ok = storage_finish(out, ok);
    }
    free(buf);
    if (in) {
        fclose(in);
    }
    return ok;
}

/* Delete a file whose content must not be used any more. If the card does not delete it, empty it: a file with a size counts as
 * complete at the next boot. */
static bool discard(const char *path)
{
    if (unlink(path) == 0 || errno == ENOENT) {
        return true;
    }
    FILE *f = fopen(path, "wb");
    return f && storage_finish(f, true);
}

/* REQ-0024: replace a file so that a power failure never loses both versions.
 * No rename: FatFs writes the new directory entry before it removes the old one, and a power failure in between leaves two
 * names for the same clusters; deleting one of them then destroys the other. So the complete new version waits in `tmp`
 * while `path` is overwritten. FatFs stores the size of a file only when it is synced: a tmp with a size is complete
 * (storage_finish() empties the ones that are not), and storage_recover_dir() repeats the copy.
 * fresh: a write that is going on; `path` holds the old version. Otherwise a retry: tmp may be the only version, keep it
 * until the copy is done. */
static esp_err_t apply_tmp(const char *tmp, const char *path, bool fresh)
{
    const long now = file_size(path);
    if (now < 0 && errno != ENOENT) {
        if (fresh) {
            discard(tmp);
        }
        return ESP_FAIL;        /* it is not known what would be overwritten */
    }
    const long next = file_size(tmp);
    if (next < 0) {
        if (fresh) {
            discard(tmp);
        }
        return ESP_FAIL;
    }
    /* Overwriting frees the old version first, so make sure that the new one fits. */
    const long more = next - (now > 0 ? now : 0);
    if (fresh && more > 0 && storage_free_bytes() < (uint64_t)more + FREE_MARGIN) {
        discard(tmp);
        return ESP_FAIL;
    }
    bool touched = false;
    if (!copy_data(tmp, path, &touched)) {
        if (touched) {
            discard(path);  /* no part of the content may stay, also if storage_finish() could not empty it */
        }
        /* fopen() may fail after it has emptied `path` (FatFs cannot read the FAT, Picolibc has no memory for its buffer) */
        const long left = file_size(path);
        if (fresh && (now < 0 ? left <= 0 : !touched && left == now)) {
            discard(tmp);   /* nothing is lost without it, and what was reported as failed must not appear at the next boot */
        }                   /* else keep tmp: it is the only complete version now */
        return ESP_FAIL;
    }
    unlink(tmp);            /* if this fails, the next boot copies the same content once more */
    return ESP_OK;
}

/* The card failed while `path` was overwritten: tmp is the only version. */
static bool pending(const char *tmp, const char *path)
{
    return file_size(path) <= 0 && file_size(tmp) > 0;
}

bool storage_interrupted(const char *path)
{
    char tmp[STORAGE_PATH_MAX];
    return tmp_of(tmp, path) && pending(tmp, path);
}

/* Before tmp is used for another version. */
static bool settle(const char *tmp, const char *path)
{
    return !pending(tmp, path) || apply_tmp(tmp, path, false) == ESP_OK;
}

bool storage_name_clash(const char *path)
{
    const char *name = strrchr(path, '/');
    char dir[STORAGE_PATH_MAX];
    if (!name || snprintf(dir, sizeof(dir), "%.*s", (int)(name - path), path) >= (int)sizeof(dir)) {
        return false;
    }
    bool clash = false;
    storage_lock();
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && !clash && (e = readdir(d)) != NULL) {
        clash = strcasecmp(e->d_name, name + 1) == 0 && strcmp(e->d_name, name + 1) != 0;
    }
    if (d) {
        closedir(d);
    }
    storage_unlock();
    return clash;
}

esp_err_t storage_delete(const char *path)
{
    char tmp[STORAGE_PATH_MAX];
    if (!tmp_of(tmp, path)) {
        return ESP_ERR_INVALID_ARG;
    }
    storage_lock();
    esp_err_t err = ESP_OK;
    if (unlink(tmp) != 0 && errno != ENOENT) {
        err = ESP_FAIL;     /* it would bring the file back at the next boot */
    } else if (unlink(path) != 0) {
        err = errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    storage_unlock();
    return err;
}

esp_err_t storage_write_file(const char *path, const void *data, size_t len)
{
    char tmp[STORAGE_PATH_MAX];
    if (!tmp_of(tmp, path)) {
        return ESP_ERR_INVALID_ARG;
    }
    storage_lock();
    esp_err_t err = ESP_FAIL;
    FILE *f = settle(tmp, path) ? fopen(tmp, "wb") : NULL;
    if (f) {
        if (storage_finish(f, fwrite(data, 1, len, f) == len)) {
            err = apply_tmp(tmp, path, true);
        } else {
            discard(tmp);       /* storage_finish() cannot empty it after an error of the card */
        }
    }
    storage_unlock();
    return err;
}

esp_err_t storage_undo_write(const char *path, const char *old)
{
    char tmp[STORAGE_PATH_MAX];
    if (!tmp_of(tmp, path)) {
        return ESP_ERR_INVALID_ARG;
    }
    storage_lock();
    esp_err_t err = ESP_OK;
    if (pending(tmp, path)) {
        bool touched;
        if (file_size(old) > 0 && copy_data(old, path, &touched)) {
            err = discard(tmp) ? ESP_OK : ESP_FAIL;    /* only now: until `path` is complete, tmp is what the next boot needs */
        } else {
            discard(path);      /* it was empty or gone before as well */
            err = ESP_FAIL;
        }
    }
    storage_unlock();
    return err;
}

esp_err_t storage_copy_file(const char *from, const char *to)
{
    char tmp[STORAGE_PATH_MAX];
    if (!tmp_of(tmp, to)) {
        return ESP_ERR_INVALID_ARG;
    }
    storage_lock();
    esp_err_t err = ESP_FAIL;
    bool touched;
    if (file_size(from) < 0) {
        err = errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    } else if (settle(tmp, to)) {
        if (copy_data(from, tmp, &touched)) {
            err = apply_tmp(tmp, to, true);
        } else {
            discard(tmp);       /* storage_finish() cannot empty it after an error of the card */
        }
    }
    storage_unlock();
    return err;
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
            apply_tmp(tmp, path, false);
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
