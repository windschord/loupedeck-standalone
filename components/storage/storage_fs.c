#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "storage.h"

#define COPY_CHUNK 4096

static bool exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static bool with_suffix(char *out, const char *path, const char *suffix)
{
    int n = snprintf(out, STORAGE_PATH_MAX, "%s%s", path, suffix);
    return n > 0 && n < STORAGE_PATH_MAX;
}

/* REQ-0024: replace a file so that a power failure never loses both versions */
static esp_err_t move_locked(const char *tmp, const char *path)
{
    char old[STORAGE_PATH_MAX];
    if (!with_suffix(old, path, STORAGE_OLD_SUFFIX)) {
        return ESP_ERR_INVALID_ARG;
    }
    bool had = exists(path);
    if (had) {
        unlink(old);    /* path is there, so an .old next to it is a leftover */
        if (rename(path, old) != 0) {
            return ESP_FAIL;
        }
    }
    if (rename(tmp, path) != 0) {
        if (had) {
            rename(old, path);
        }
        return ESP_FAIL;
    }
    unlink(old);
    return ESP_OK;
}

esp_err_t storage_move(const char *from, const char *to)
{
    storage_lock();
    esp_err_t err = move_locked(from, to);
    storage_unlock();
    return err;
}

esp_err_t storage_replace(const char *tmp, const char *path)
{
    esp_err_t err = storage_move(tmp, path);
    if (err != ESP_OK) {
        unlink(tmp);
    }
    return err;
}

/* fflush + fsync + fclose; the file is only trusted if all of them work (a full card shows up here) */
static bool finish(FILE *f, bool ok)
{
    ok = fflush(f) == 0 && ok;
    ok = fsync(fileno(f)) == 0 && ok;
    return fclose(f) == 0 && ok;
}

esp_err_t storage_write_file(const char *path, const void *data, size_t len)
{
    char tmp[STORAGE_PATH_MAX];
    if (!with_suffix(tmp, path, ".tmp")) {
        return ESP_ERR_INVALID_ARG;
    }
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        return ESP_FAIL;
    }
    if (!finish(f, fwrite(data, 1, len, f) == len)) {
        unlink(tmp);
        return ESP_FAIL;
    }
    return storage_replace(tmp, path);
}

esp_err_t storage_copy_file(const char *from, const char *to)
{
    char tmp[STORAGE_PATH_MAX];
    if (!with_suffix(tmp, to, ".tmp")) {
        return ESP_ERR_INVALID_ARG;
    }
    FILE *in = fopen(from, "rb");
    if (!in) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    char *buf = malloc(COPY_CHUNK);
    FILE *out = buf ? fopen(tmp, "wb") : NULL;
    bool ok = out != NULL;
    size_t n;
    while (ok && (n = fread(buf, 1, COPY_CHUNK, in)) > 0) {
        ok = fwrite(buf, 1, n, out) == n;
    }
    ok = ok && !ferror(in);
    if (out && !finish(out, ok)) {
        ok = false;
        unlink(tmp);
    }
    free(buf);
    fclose(in);
    return ok ? storage_replace(tmp, to) : ESP_FAIL;
}

/* First entry of `dir` that ends in .old (FAT does not guarantee a stable listing while files are renamed). */
static bool find_old(const char *dir, char *out)
{
    const size_t sl = strlen(STORAGE_OLD_SUFFIX);
    bool found = false;
    DIR *d = opendir(dir);
    if (!d) {
        return false;
    }
    struct dirent *e;
    while (!found && (e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        found = n > sl && strcmp(e->d_name + n - sl, STORAGE_OLD_SUFFIX) == 0 &&
                snprintf(out, STORAGE_PATH_MAX, "%s/%s", dir, e->d_name) < STORAGE_PATH_MAX;
    }
    closedir(d);
    return found;
}

/* REQ-0024 */
void storage_recover_dir(const char *dir)
{
    char old[STORAGE_PATH_MAX], path[STORAGE_PATH_MAX];
    while (find_old(dir, old)) {
        memcpy(path, old, sizeof(path));
        path[strlen(path) - strlen(STORAGE_OLD_SUFFIX)] = 0;
        /* path missing: interrupted between the two renames; that save was never reported as done, so take the old one */
        if ((exists(path) ? unlink(old) : rename(old, path)) != 0) {
            return;     /* card trouble: do not loop on the same entry */
        }
    }
}

esp_err_t storage_remove_tree(const char *dir)
{
    for (;;) {
        DIR *d = opendir(dir);
        if (!d) {
            return errno == ENOENT ? ESP_OK : ESP_FAIL;
        }
        char path[STORAGE_PATH_MAX];
        bool found = false, fits = true;
        struct dirent *e;
        while (!found && (e = readdir(d)) != NULL) {
            if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) {
                found = true;
                fits = snprintf(path, sizeof(path), "%s/%s", dir, e->d_name) < (int)sizeof(path);
            }
        }
        closedir(d);
        if (!found) {
            return rmdir(dir) == 0 ? ESP_OK : ESP_FAIL;
        }
        struct stat st;
        if (!fits || stat(path, &st) != 0) {
            return ESP_FAIL;
        }
        if (S_ISDIR(st.st_mode)) {
            esp_err_t err = storage_remove_tree(path);
            if (err != ESP_OK) {
                return err;
            }
        } else if (unlink(path) != 0) {
            return ESP_FAIL;
        }
    }
}
