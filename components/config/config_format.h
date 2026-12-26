/*
 * The number of the format of config.json ("format") and the conversion of older files (REQ-0038, REQ-0051, REQ-0052). Pure cJSON code,
 * tested on the host.
 *
 * Raise CONFIG_FORMAT when a file written by the new firmware could be refused or misunderstood by the firmware before it (a
 * new kind of value, a moved or renamed item, ...), and add the step in config_format.c. An item that older firmware may
 * simply ignore needs no new number.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"
#include "esp_err.h"

#define CONFIG_FORMAT 1     /* what this firmware writes. Files without a number are format 1. */

/** Changes a document of one format into the next one; false: impossible. NULL instead of a function: only the number changes. */
typedef bool (*config_step_t)(cJSON *root);
/** config_steps[n] leads from format n to n + 1 ([0] is not used). */
extern const config_step_t config_steps[CONFIG_FORMAT];

/** 1 if there is no number, 0 if it is not a whole number from 1. */
int config_format_of(const cJSON *root);
/** Only sets the number. False: no memory. */
bool config_set_format(cJSON *root, int n);
/**
 * Bring `root` from its format to `current` (which is then its number, also if it had none). *from: the format it had.
 * ESP_ERR_NOT_SUPPORTED: it is newer than `current`, and unchanged. Other errors: the number or the content is broken.
 */
esp_err_t config_convert(cJSON *root, int current, const config_step_t *steps, int *from, char *err, size_t err_len);
