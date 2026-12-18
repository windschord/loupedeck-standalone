#include "auth_store.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TMP_SUFFIX ".tmp"

static void tmp_path(const char *path, char *out, size_t cap)
{
    snprintf(out, cap, "%s" TMP_SUFFIX, path);
}

auth_load_result_t auth_store_load(auth_t *a, const char *path)
{
    char tmp[128];
    tmp_path(path, tmp, sizeof(tmp));
    unlink(tmp);   /* an interrupted save leaves this behind; the real file is still the last complete one */
    auth_init(a);
    FILE *f = fopen(path, "rb");
    if (!f) {
        return AUTH_LOAD_MISSING;
    }
    char *buf = malloc(AUTH_FILE_MAX + 2);
    if (!buf) {
        fclose(f);
        a->kind = AUTH_CORRUPT;
        return AUTH_LOAD_CORRUPT;
    }
    size_t n = fread(buf, 1, AUTH_FILE_MAX + 1, f);
    fclose(f);
    auth_err_t e = auth_parse(a, buf, n);
    auth_wipe(buf, AUTH_FILE_MAX + 2);
    free(buf);
    if (e != AUTH_OK) {
        auth_init(a);
        a->kind = AUTH_CORRUPT;
        return AUTH_LOAD_CORRUPT;
    }
    return AUTH_LOAD_OK;
}

auth_err_t auth_store_save(const auth_t *a, const char *path)
{
    char tmp[128];
    tmp_path(path, tmp, sizeof(tmp));
    char *buf = malloc(AUTH_FILE_MAX + 2);
    if (!buf) {
        return AUTH_E_IO;
    }
    size_t n = auth_serialize(a, buf, AUTH_FILE_MAX + 1);
    if (n == 0 || n > AUTH_FILE_MAX) {
        auth_wipe(buf, AUTH_FILE_MAX + 2);
        free(buf);
        return AUTH_E_IO;
    }
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        auth_wipe(buf, AUTH_FILE_MAX + 2);
        free(buf);
        return AUTH_E_IO;
    }
    bool ok = fwrite(buf, 1, n, f) == n;
    ok = (fflush(f) == 0) && ok;
    ok = (fsync(fileno(f)) == 0) && ok;
    ok = (fclose(f) == 0) && ok;
    auth_wipe(buf, AUTH_FILE_MAX + 2);
    free(buf);
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return AUTH_E_IO;
    }
    return AUTH_OK;
}

void auth_store_remove(const char *path)
{
    char tmp[128];
    tmp_path(path, tmp, sizeof(tmp));
    unlink(tmp);
    unlink(path);
}
