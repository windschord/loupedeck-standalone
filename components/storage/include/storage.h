/*
 * SD card storage (SDMMC 4 bit, FAT). The card is to be the only place user data is written to, so that the internal
 * flash does not wear out; without a readable card the firmware does not start (see main/sd_wait.c).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STORAGE_MOUNT_POINT "/sd"
#define STORAGE_DATA_DIR    STORAGE_MOUNT_POINT "/loupedeck"   /* everything we own; other files on the card are not touched */

typedef enum {
    STORAGE_READY = 0,
    STORAGE_NO_CARD,        /* no card answers in the slot, or its sectors cannot be read (bad contact) */
    STORAGE_UNREADABLE,     /* the card can be read but holds no FAT file system (exFAT, unformatted, ...) */
} storage_state_t;

/**
 * Power-cycle the card and mount it at STORAGE_MOUNT_POINT. Never formats the card. May be called again after a failure.
 * err (optional) receives the driver's error for the log.
 */
storage_state_t storage_mount(esp_err_t *err);

/**
 * Serializes "replace / delete a file" (the helpers below take it themselves) with "open and read a file": FatFs refuses to
 * overwrite or delete a file that another task has open. Hold it only for the duration of a read; recursive.
 */
void storage_lock(void);
void storage_unlock(void);

/** Free bytes on the card (0 if unknown). */
uint64_t storage_free_bytes(void);

/**
 * Call after a write (or the read of config.json) failed. There is no card detect pin, so this is how a pulled card is
 * noticed: if the card does not answer any more, the device restarts a second later (after the caller has reported its
 * error) and then asks for a card. Does nothing else if the card answers (full, damaged file, ...).
 */
void storage_io_failed(const char *what);

/* ---- file helpers (storage_fs.c, plain POSIX, tested on the host) ---- */

#define STORAGE_TMP_SUFFIX ".tmp"
#define STORAGE_PATH_MAX   128

/**
 * Close a file that was written: flush, sync, close. True if everything is on the card. Otherwise (or if `ok` is false: the
 * caller could not write all of it) the file is left empty, so that nobody takes it for a complete one.
 */
bool storage_finish(FILE *f, bool ok);
/**
 * Write `len` bytes to path.tmp, then overwrite `path` with it. A power failure at any moment leaves the old or the new
 * version, if storage_recover_dir() runs at the next boot. On failure `path` is normally unchanged; only if the card fails
 * while `path` is overwritten, it is gone and path.tmp holds the new version until a retry works
 * (storage_interrupted()).
 */
esp_err_t storage_write_file(const char *path, const void *data, size_t len);
/** True if `path` is empty or gone because overwriting it failed half-way and could not be repeated yet. */
bool storage_interrupted(const char *path);
/** True if a file exists whose name differs from that of `path` only in upper/lower case: for FAT it is the same file. */
bool storage_name_clash(const char *path);
/** Delete a file written with these functions. ESP_ERR_NOT_FOUND: there was none. */
esp_err_t storage_delete(const char *path);
/** Finish the storage_write_file() calls in `dir` that a power failure interrupted. Call once at boot. */
void storage_recover_dir(const char *dir);
/** Copy one file, `to` is written like by storage_write_file(). ESP_ERR_NOT_FOUND: `from` does not exist. */
esp_err_t storage_copy_file(const char *from, const char *to);
/** Delete everything in `dir` except the entry `keep` (may be NULL). Deletes as much as it can; ESP_FAIL: something stayed. */
esp_err_t storage_clear_dir(const char *dir, const char *keep);
/** Delete `dir` and everything below it. ESP_OK also if it does not exist. */
esp_err_t storage_remove_tree(const char *dir);

/* ---- small files whose content changes often (storage_autosave.c) ----
 * The owner keeps the value in RAM and marks the file when it changes. One task writes all marked files every
 * STORAGE_AUTOSAVE_MS, and only if the content is really different, so that the card does not wear out faster than needed. */

#define STORAGE_AUTOSAVE_MS 2000
#define STORAGE_AUTOSAVE_RETRY 15       /* e.g. card full: do not hammer it */

typedef struct storage_autosave {
    const char *path;
    /** The current content (malloc'd, NULL: no memory). Runs on the saver task while it holds storage_lock(), so the owner
     *  must not take storage_lock() while it holds a lock that this function needs. */
    char *(*text)(void);
    /* private */
    bool dirty;
    char *last;                     /* what the file holds (malloc'd; may be set before storage_autosave_add()); NULL: unknown */
    int wait;                       /* passes left until a failed write is tried again */
    struct storage_autosave *next;
} storage_autosave_t;

/** Register a file (static storage). At boot only, before storage_autosave_start(). */
void storage_autosave_add(storage_autosave_t *a);
/** The content has changed. Never blocks. */
void storage_autosave_mark(storage_autosave_t *a);
/** Write the marked files now. False: one could not be written; it is tried again after STORAGE_AUTOSAVE_RETRY calls, the
 *  other files are not affected. */
bool storage_autosave_run(void);
/** The files were deleted: do not write a content again that was marked before, but any content marked from now on. */
void storage_autosave_forget(void);
/** Start the saver task. */
esp_err_t storage_autosave_start(void);

#ifdef __cplusplus
}
#endif
