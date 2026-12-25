#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "script.h"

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

esp_err_t script_store_write(const char *name, const char *data, size_t len)
{
    if (!script_name_valid(name) || len > SCRIPT_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    char path[80];
    path_of(name, path, sizeof(path));
    if (storage_name_clash(path)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = storage_write_file(path, data, len);
    if (err != ESP_OK) {
        storage_io_failed("saving a script");
    }
    return err;
}

/* Never over a file of the user, whatever is in it. A save that failed half-way is still in the .tmp file. */
esp_err_t script_store_seed(const char *name, const char *data, size_t len)
{
    if (!script_name_valid(name)) {
        return ESP_ERR_INVALID_ARG;
    }
    char path[80];
    path_of(name, path, sizeof(path));
    struct stat st;
    storage_lock();
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (stat(path, &st) != 0 && errno == ENOENT && !storage_interrupted(path)) {
        err = script_store_write(name, data, len);
    }
    storage_unlock();
    return err;
}

static esp_err_t read_locked(const char *name, char **buf, size_t *len)
{
    if (!script_name_valid(name)) {
        return ESP_ERR_INVALID_ARG;
    }
    char path[80];
    path_of(name, path, sizeof(path));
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

esp_err_t script_store_read(const char *name, char **buf, size_t *len)
{
    storage_lock();     /* a PUT may replace the file meanwhile */
    esp_err_t err = read_locked(name, buf, len);
    storage_unlock();
    return err;
}

esp_err_t script_store_delete(const char *name)
{
    if (!script_name_valid(name)) {
        return ESP_ERR_INVALID_ARG;
    }
    char path[80];
    path_of(name, path, sizeof(path));
    esp_err_t err = storage_delete(path);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        storage_io_failed("deleting a script");
    }
    return err == ESP_OK ? ESP_OK : ESP_ERR_NOT_FOUND;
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
