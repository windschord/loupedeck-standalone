/* Credential file (separate from config.json): atomic save (tmp + fsync + rename), fail-closed load. Plain stdio, host testable. */
#pragma once
#include "auth_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* LittleFS mount point is "/data" (CONFIG_MOUNT_POINT in config.h). Never part of config.json / exports / logs. */
#define AUTH_FILE_PATH "/data/auth.dat"

typedef enum { AUTH_LOAD_OK = 0, AUTH_LOAD_MISSING, AUTH_LOAD_CORRUPT } auth_load_result_t;

/** MISSING -> *a = fresh AUTH_UNSET. CORRUPT (unreadable / bad checksum / malformed) -> *a = {kind AUTH_CORRUPT}: fail closed. */
auth_load_result_t auth_store_load(auth_t *a, const char *path);
/** Write path.tmp, flush + fsync, rename over path. On any failure the old file is untouched and the tmp file removed. */
auth_err_t auth_store_save(const auth_t *a, const char *path);
/** Delete the file (and a stale tmp). */
void auth_store_remove(const char *path);

#ifdef __cplusplus
}
#endif
