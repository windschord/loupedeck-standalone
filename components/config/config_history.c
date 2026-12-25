#include "config_history.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#include "storage.h"

#define ID_MAX 999999u

/* "000123.json" -> 123; 0: not one of ours */
static uint32_t id_of(const char *name)
{
    uint32_t id = 0;
    for (int i = 0; i < 6; i++) {
        if (name[i] < '0' || name[i] > '9') {
            return 0;
        }
        id = id * 10 + (uint32_t)(name[i] - '0');
    }
    return strcmp(name + 6, ".json") == 0 ? id : 0;
}

bool config_history_path(const char *dir, uint32_t id, char *out, size_t len)
{
    int n = snprintf(out, len, "%s/%06u.json", dir, (unsigned)id);
    return id > 0 && id <= ID_MAX && n > 0 && (size_t)n < len;
}

int config_history_ids(const char *dir, uint32_t *ids, int max)
{
    int n = 0;
    DIR *d = opendir(dir);
    if (!d) {
        return 0;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        uint32_t id = id_of(e->d_name);
        if (id == 0) {
            continue;
        }
        /* insertion sort, newest first; if there are more than max files the oldest fall off */
        int at = n;
        while (at > 0 && ids[at - 1] < id) {
            at--;
        }
        if (at >= max) {
            continue;
        }
        int tail = (n < max ? n : max - 1) - at;
        memmove(&ids[at + 1], &ids[at], (size_t)tail * sizeof(ids[0]));
        ids[at] = id;
        if (n < max) {
            n++;
        }
    }
    closedir(d);
    return n;
}

bool config_same_content(const char *a, const char *b)
{
    FILE *fa = fopen(a, "rb"), *fb = fopen(b, "rb");
    char ba[128], bb[sizeof(ba)];
    bool same = fa && fb;
    size_t n = 0;
    do {
        n = same ? fread(ba, 1, sizeof(ba), fa) : 0;
        same = same && fread(bb, 1, sizeof(bb), fb) == n && memcmp(ba, bb, n) == 0;
    } while (same && n > 0);
    same = same && feof(fa) && feof(fb);    /* not only !ferror(): without memory for its buffer, Picolibc's fread() just returns 0 */
    if (fa) {
        fclose(fa);
    }
    if (fb) {
        fclose(fb);
    }
    return same;
}

/* REQ-0028: keep the version that is about to be replaced */
esp_err_t config_history_add(const char *dir, const char *src, uint32_t *id)
{
    struct stat st;
    if (stat(src, &st) != 0 || st.st_size == 0) {
        return ESP_ERR_NOT_FOUND;
    }
    uint32_t newest = 0;
    char path[STORAGE_PATH_MAX];
    if (config_history_ids(dir, &newest, 1) == 1 && config_history_path(dir, newest, path, sizeof(path)) &&
        config_same_content(src, path)) {
        *id = newest;       /* left by a save that a power failure interrupted before it replaced src */
        return ESP_OK;
    }
    if (!config_history_path(dir, newest + 1, path, sizeof(path))) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = storage_copy_file(src, path);
    if (err == ESP_OK) {
        const struct utimbuf t = { .actime = st.st_mtime, .modtime = st.st_mtime };
        utime(path, &t);    /* only for display */
        *id = newest + 1;
    }
    return err;
}

/* REQ-0028: the number of versions is limited */
void config_history_prune(const char *dir, int keep)
{
    /* One pass per file above the limit: normally one, many only after the limit was lowered. */
    for (;;) {
        uint32_t oldest = 0;
        int n = 0;
        DIR *d = opendir(dir);
        if (!d) {
            return;
        }
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            uint32_t id = id_of(e->d_name);
            if (id) {
                n++;
                if (oldest == 0 || id < oldest) {
                    oldest = id;
                }
            }
        }
        closedir(d);
        char path[STORAGE_PATH_MAX];
        if (n <= keep || !config_history_path(dir, oldest, path, sizeof(path)) || unlink(path) != 0) {
            return;
        }
    }
}
