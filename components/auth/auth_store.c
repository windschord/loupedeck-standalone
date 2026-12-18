#include "auth_store.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TMP_SUFFIX ".tmp"

auth_load_result_t auth_store_load_b(auth_t *a, const auth_backend_t *be)
{
    auth_init(a);
    char *buf = malloc(AUTH_FILE_MAX + 2);
    if (!buf) {
        a->kind = AUTH_CORRUPT;
        return AUTH_LOAD_CORRUPT;
    }
    size_t n = 0;
    int rc = be->read(be->ctx, buf, AUTH_FILE_MAX + 2, &n);
    if (rc == 1) {
        free(buf);
        return AUTH_LOAD_MISSING;
    }
    auth_err_t e = rc == 0 ? auth_parse(a, buf, n) : AUTH_E_IO;
    auth_wipe(buf, AUTH_FILE_MAX + 2);
    free(buf);
    if (e != AUTH_OK) {
        auth_init(a);
        a->kind = AUTH_CORRUPT;
        return AUTH_LOAD_CORRUPT;
    }
    return AUTH_LOAD_OK;
}

auth_err_t auth_store_save_b(const auth_t *a, const auth_backend_t *be)
{
    char *buf = malloc(AUTH_FILE_MAX + 2);
    if (!buf) {
        return AUTH_E_IO;
    }
    size_t n = auth_serialize(a, buf, AUTH_FILE_MAX + 1);
    int rc = (n == 0 || n > AUTH_FILE_MAX) ? -1 : be->write(be->ctx, buf, n);
    auth_wipe(buf, AUTH_FILE_MAX + 2);
    free(buf);
    return rc == 0 ? AUTH_OK : AUTH_E_IO;
}

/* ---- stdio file backend ---- */

static void tmp_path(const char *path, char *out, size_t cap)
{
    snprintf(out, cap, "%s" TMP_SUFFIX, path);
}

static int file_read(void *ctx, char *buf, size_t cap, size_t *n)
{
    const char *path = ctx;
    char tmp[128];
    tmp_path(path, tmp, sizeof(tmp));
    unlink(tmp);   /* an interrupted save leaves this behind; the real file is still the last complete one */
    FILE *f = fopen(path, "rb");
    if (!f) {
        return 1;
    }
    *n = fread(buf, 1, cap - 1, f);
    fclose(f);
    return 0;
}

static int file_write(void *ctx, const char *buf, size_t n)
{
    const char *path = ctx;
    char tmp[128];
    tmp_path(path, tmp, sizeof(tmp));
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        return -1;
    }
    bool ok = fwrite(buf, 1, n, f) == n;
    ok = (fflush(f) == 0) && ok;
    ok = (fsync(fileno(f)) == 0) && ok;
    ok = (fclose(f) == 0) && ok;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static void file_erase(void *ctx)
{
    const char *path = ctx;
    char tmp[128];
    tmp_path(path, tmp, sizeof(tmp));
    unlink(tmp);
    unlink(path);
}

void auth_backend_file(auth_backend_t *be, const char *path)
{
    be->read = file_read;
    be->write = file_write;
    be->erase = file_erase;
    be->ctx = (void *)path;
}

auth_load_result_t auth_store_load(auth_t *a, const char *path)
{
    auth_backend_t be;
    auth_backend_file(&be, path);
    return auth_store_load_b(a, &be);
}

auth_err_t auth_store_save(const auth_t *a, const char *path)
{
    auth_backend_t be;
    auth_backend_file(&be, path);
    return auth_store_save_b(a, &be);
}

void auth_store_remove(const char *path)
{
    file_erase((void *)path);
}
