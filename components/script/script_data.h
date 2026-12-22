/*
 * What scripts keep with ld.save(): named JSON values. Plain C without locking or files, tested on the host; the firmware
 * side is script_datafile.c. The file is a JSON object with one value per line, which spares a JSON parser here (cJSON would
 * also turn large integers into rounded ones):
 *   {
 *   "count":12,
 *   "scene":{"name":"night"}
 *   }
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

#define SCRIPT_DATA_KEY_MAX   32
#define SCRIPT_DATA_MAX_BYTES (32 * 1024)     /* all names and values together */

typedef struct {
    char *lines;        /* "name":value\n ... (malloc'd, NULL: empty) */
    size_t len;
} script_data_t;

typedef enum { SCRIPT_DATA_OK = 0, SCRIPT_DATA_SAME /* it already had that value */, SCRIPT_DATA_FULL, SCRIPT_DATA_NO_MEM,
               SCRIPT_DATA_UNREADABLE /* the file could not be read at boot: refuse to replace it */,
               SCRIPT_DATA_DELETED /* all data was deleted while this script was running */, SCRIPT_DATA_DAMAGED } script_data_result_t;

/* 1..32 of A-Z a-z 0-9 _ . - */
bool script_data_name_ok(const char *name);
/* json: one line; NULL: delete. The name must be valid. */
script_data_result_t script_data_set(script_data_t *d, const char *name, const char *json);
/* *json: malloc'd copy of the JSON text, NULL if it is not there. SCRIPT_DATA_OK or _NO_MEM. */
script_data_result_t script_data_get(const script_data_t *d, const char *name, char **json);
/* The whole file (malloc'd; NULL: no memory) */
char *script_data_text(const script_data_t *d);
/* The opposite, into an empty *d. SCRIPT_DATA_OK, _DAMAGED (not in the format above) or _NO_MEM; *d stays empty then. */
script_data_result_t script_data_parse(script_data_t *d, const char *text);
void script_data_free(script_data_t *d);
