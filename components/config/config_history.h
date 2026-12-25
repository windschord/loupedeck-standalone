/*
 * Previous versions of config.json as numbered files <dir>/000001.json, ... (a higher number is newer).
 * Plain POSIX on top of storage.h, tested on the host.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/** Numbers of the stored versions, newest first. Returns how many were written to ids (<= max). */
int config_history_ids(const char *dir, uint32_t *ids, int max);
/** Path of version `id`; false if it does not fit. */
bool config_history_path(const char *dir, uint32_t id, char *out, size_t len);
/** Copy the file `src` (with its modification time) as a new version. *id: its number.
 * If the newest version already has this content, nothing is added. ESP_ERR_NOT_FOUND: no src. */
esp_err_t config_history_add(const char *dir, const char *src, uint32_t *id);
/** True if both files could be read and hold the same. */
bool config_same_content(const char *a, const char *b);
/** Delete the oldest versions until at most `keep` are left. */
void config_history_prune(const char *dir, int keep);
