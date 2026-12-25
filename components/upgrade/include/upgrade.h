/*
 * The firmware is only upgraded, never downgraded (REQ-0051): a release that is older than one that already ran on this device does
 * not start. Nothing on the device can stop esptool from writing an old firmware, so the old firmware itself has to notice.
 *
 * The version is that of ESP-IDF: `git describe` of the built checkout. Only a clean build of a release tag has a plain number
 * (v0.1.0-rc.1, v1.2.0). Every other build (v0.1.0-rc.1-5-g1a2b3c4, 1a2b3c4-dirty) is made while developing: it is neither
 * compared nor remembered, so that branches can be tried in any order. The formats of the stored data protect the data then
 * (config_newer_format(), NVS). Do not add a version.txt: ESP-IDF would give its number to all of these builds.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef struct { int part[4]; } upgrade_release_t;     /* major, minor, patch, number of the release candidate (none: INT_MAX) */

/** Pure. False: not the number of a release. */
bool upgrade_parse(const char *version, upgrade_release_t *out);
/** Pure. <0, 0, >0 like strcmp(). */
int upgrade_compare(const upgrade_release_t *a, const upgrade_release_t *b);

/**
 * True: `version` (this firmware) is a release, and a newer one already ran here; its number is in newest. Otherwise remembers this
 * release in NVS if it is the newest one. Call it after nvs_flash_init(), before anything reads or changes stored data.
 */
bool upgrade_is_downgrade(const char *version, char *newest, size_t newest_len);
