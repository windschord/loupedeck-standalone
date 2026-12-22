/*
 * SD card storage (SDMMC 4 bit, FAT). The card is to be the only place user data is written to, so that the internal
 * flash does not wear out; without a readable card the firmware does not start (see main/sd_wait.c).
 */
#pragma once
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STORAGE_MOUNT_POINT "/sd"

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

#ifdef __cplusplus
}
#endif
