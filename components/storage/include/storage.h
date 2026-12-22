/*
 * SD card storage (SDMMC 4 bit, FAT). The card is the only place user data is written to, so that the internal flash
 * does not wear out; without a readable card the firmware does not start (see main/sd_wait.c).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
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
 * Serializes "replace / delete a file" (storage_replace() takes it itself) with "open and read a file": FatFs refuses to
 * rename or delete a file that another task has open. Hold it only for the duration of a read; recursive.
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

#define STORAGE_OLD_SUFFIX ".old"
#define STORAGE_PATH_MAX   128

/**
 * rename() that also replaces an existing `to`, which FAT cannot do by itself: the previous version is parked as to.old in
 * between, and storage_recover_dir() puts it back if the power fails at that moment. On failure both files are unchanged.
 */
esp_err_t storage_move(const char *from, const char *to);
/** storage_move() for a completely written temporary file; on failure `tmp` is removed. */
esp_err_t storage_replace(const char *tmp, const char *path);
/** Write `len` bytes to path.tmp, flush them to the card and storage_replace() path. */
esp_err_t storage_write_file(const char *path, const void *data, size_t len);
/** Finish or undo the storage_replace() calls in `dir` that a power failure interrupted. Call once at boot. */
void storage_recover_dir(const char *dir);
/** Copy one file (via storage_replace(), so the destination is complete or absent). */
esp_err_t storage_copy_file(const char *from, const char *to);
/** Delete `dir` and everything below it. ESP_OK also if it does not exist. */
esp_err_t storage_remove_tree(const char *dir);

#ifdef __cplusplus
}
#endif
