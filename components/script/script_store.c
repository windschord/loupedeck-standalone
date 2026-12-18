#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_littlefs.h"
#include "script.h"
#include "script_gate.h"

bool script_name_valid(const char *name)
{
    if (!name) {
        return false;
    }
    size_t n = strlen(name);
    if (n < 4 || n > 35 || strcmp(name + n - 3, ".be") != 0) {
        return false;
    }
    for (size_t i = 0; i < n - 3; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

static void path_of(const char *name, char *out, size_t len)
{
    snprintf(out, len, SCRIPT_DIR "/%s", name);
}

/* The scripts that stay if `name` is (re)written: count and total size of every other script file. */
static void others_of(const char *name, size_t *bytes, int *count)
{
    *bytes = 0;
    *count = 0;
    DIR *d = opendir(SCRIPT_DIR);
    if (!d) {
        return;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (script_name_valid(e->d_name) && strcmp(e->d_name, name) != 0) {
            char path[80];
            struct stat st;
            path_of(e->d_name, path, sizeof(path));
            *bytes += stat(path, &st) == 0 && st.st_size > 0 ? (size_t)st.st_size : 0;
            (*count)++;
        }
    }
    closedir(d);
}

/* The partition also holds config.json (written as tmp + rename, plus a .bad copy), icons and fonts: scripts are
 * capped in total and may not use the space the configuration needs to be saved. */
static esp_err_t quota_ok(const char *name, size_t len)
{
    size_t others;
    int n;
    size_t total = 0, used = 0;
    others_of(name, &others, &n);
    bool known = esp_littlefs_info("littlefs", &total, &used) == ESP_OK && total >= used;
    if (!known) {
        return ESP_ERR_INVALID_STATE;   /* storage not mounted (config runs on RAM defaults): not a quota problem */
    }
    switch (script_quota_check(others, n, len, true, (uint64_t)(total - used))) {
    case SCRIPT_QUOTA_OK:
        return ESP_OK;
    case SCRIPT_QUOTA_FLASH:
        return ESP_ERR_NO_MEM;
    default:
        return ESP_ERR_INVALID_SIZE;
    }
}

esp_err_t script_store_write(const char *name, const char *data, size_t len)
{
    if (!script_name_valid(name) || len > SCRIPT_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    mkdir(SCRIPT_DIR, 0755);
    esp_err_t q = quota_ok(name, len);
    if (q != ESP_OK) {
        return q;
    }
    char path[80], tmp[88];
    path_of(name, path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        return ESP_FAIL;
    }
    bool ok = fwrite(data, 1, len, f) == len;
    ok = (fclose(f) == 0) && ok;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t script_store_read(const char *name, char **buf, size_t *len)
{
    if (!script_name_valid(name)) {
        return ESP_ERR_INVALID_ARG;
    }
    char path[80];
    path_of(name, path, sizeof(path));
    /* Open once and size the buffer from the same descriptor: a concurrent PUT replaces the file by rename(), so a
     * separate stat() could describe a different (older/shorter) file than the one fopen() then reads. */
    FILE *f = fopen(path, "rb");
    if (!f) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    struct stat st;
    if (fstat(fileno(f), &st) != 0) {
        fclose(f);
        return ESP_FAIL;
    }
    if (st.st_size < 0 || st.st_size > SCRIPT_MAX_BYTES) {
        fclose(f);
        return ESP_ERR_INVALID_SIZE;   /* larger than SCRIPT_MAX_BYTES */
    }
    char *b = malloc((size_t)st.st_size + 1);
    if (!b) {
        fclose(f);
        return ESP_ERR_NO_MEM;
    }
    size_t n = fread(b, 1, (size_t)st.st_size, f);
    fclose(f);
    if (n != (size_t)st.st_size) {
        free(b);
        return ESP_FAIL;
    }
    b[n] = 0;
    *buf = b;
    if (len) {
        *len = n;
    }
    return ESP_OK;
}

esp_err_t script_store_delete(const char *name)
{
    if (!script_name_valid(name)) {
        return ESP_ERR_INVALID_ARG;
    }
    char path[80];
    path_of(name, path, sizeof(path));
    return unlink(path) == 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

cJSON *script_store_list(void)
{
    cJSON *arr = cJSON_CreateArray();
    DIR *d = opendir(SCRIPT_DIR);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (script_name_valid(e->d_name)) {
                char path[80];
                struct stat st;
                path_of(e->d_name, path, sizeof(path));
                cJSON *o = cJSON_CreateObject();
                cJSON_AddStringToObject(o, "name", e->d_name);
                cJSON_AddNumberToObject(o, "size", stat(path, &st) == 0 ? (double)st.st_size : 0);
                cJSON_AddItemToArray(arr, o);
            }
        }
        closedir(d);
    }
    return arr;
}
