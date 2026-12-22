#pragma once
#include <stdbool.h>
#include "esp_err.h"

/**
 * One-time move from firmware versions that kept the user data in the internal flash (LittleFS): copy config, icons, font
 * and scripts to the card. The flash is only read. *found: the flash holds a config.json (false for a blank partition).
 * *skipped: files not copied because FAT cannot hold two names that differ only in case. Files that are on the card already
 * are kept.
 * Fails if the flash holds something that cannot be read. config.json is copied last, so an interrupted copy starts over at
 * the next boot. The caller must run this only once per card: the copy in the flash gets older and older.
 * pairing: also copy the PC pairing (pclink.tok).
 */
esp_err_t flash_migrate_to_card(bool *found, int *skipped, bool pairing);
