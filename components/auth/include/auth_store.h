/*
 * Persistence of the credential record. The firmware keeps it in NVS (namespace "auth"), outside LittleFS, so that
 * POST /api/storage/format cannot erase it (REQ-0109, REQ-0638). Host tests use a stdio file backend (atomic: tmp +
 * fsync + rename) and an in-memory backend. Load is fail-closed: an unreadable record means AUTH_CORRUPT.
 */
#pragma once
#include "auth_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { AUTH_LOAD_OK = 0, AUTH_LOAD_MISSING, AUTH_LOAD_CORRUPT } auth_load_result_t;

typedef struct {
    /** 0 ok (*n bytes in buf), 1 missing, <0 read error. cap >= AUTH_FILE_MAX + 1. */
    int (*read)(void *ctx, char *buf, size_t cap, size_t *n);
    /** 0 ok; on failure the previous record must still be intact (atomic replace). */
    int (*write)(void *ctx, const char *buf, size_t n);
    void (*erase)(void *ctx);
    void *ctx;
} auth_backend_t;

/** MISSING -> *a = fresh AUTH_UNSET. CORRUPT (unreadable / bad checksum / malformed) -> *a = {kind AUTH_CORRUPT}. */
auth_load_result_t auth_store_load_b(auth_t *a, const auth_backend_t *be);
auth_err_t auth_store_save_b(const auth_t *a, const auth_backend_t *be);

/* stdio file backend (host tests; also usable on a file system): write path.tmp, flush + fsync, rename over path. */
void auth_backend_file(auth_backend_t *be, const char *path);
auth_load_result_t auth_store_load(auth_t *a, const char *path);
auth_err_t auth_store_save(const auth_t *a, const char *path);
void auth_store_remove(const char *path);

#ifdef __cplusplus
}
#endif
