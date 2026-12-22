#pragma once
#include <stdbool.h>
#include "esp_err.h"

/**
 * One-time move from firmware versions that kept the user data in the internal flash (LittleFS): copy config, icons, font
 * and scripts to the card. The flash is only read. *found: the flash holds a config.json. The caller runs this only while
 * the card has no config.json; that file is copied last, so an interrupted copy starts over at the next boot.
 */
esp_err_t flash_migrate_to_card(bool *found);
