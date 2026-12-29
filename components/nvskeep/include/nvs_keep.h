#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/* NVS holds what the user registered: the password, API tokens and service links. ESP-IDF's usual answer to "no free pages"
 * is to erase all of it. Here nothing is lost (REQ-0037): the entries are written again into an erased partition, which makes
 * room, with a complete copy in the partition nvs_keep until that is done. */
typedef enum {
    NVS_KEEP_AS_IS,         /* nothing to repair */
    NVS_KEEP_REPAIRED,      /* there was no free page; now there is, and all entries are back */
    NVS_KEEP_READ_ONLY,     /* it could not be repaired, or the flash cannot be written: everything can be read, but not changed.
                             * Tried again at the next boot, and after a failed write also at the next nvs_keep_save() */
} nvs_keep_result_t;

/* Instead of nvs_flash_init(), before anything else opens NVS. ESP_ERR_NVS_NO_FREE_PAGES is not returned; other errors are those
 * of nvs_flash_init(), or ESP_FAIL when an interrupted repair finds that NVS, or the mark that it was done, cannot be read; nothing is lost then. */
esp_err_t nvs_keep_init(nvs_keep_result_t *result);
/* True while it is as with NVS_KEEP_READ_ONLY: changes are refused. */
bool nvs_keep_read_only(void);

/* A value that the user registered or changed. value NULL: remove it. */
typedef enum { NVS_KEEP_U8 = 'u', NVS_KEEP_STR = 's', NVS_KEEP_BLOB = 'b' /* without a 0 in it */ } nvs_keep_kind_t;
typedef struct {
    const char *ns, *key;
    nvs_keep_kind_t kind;
    const void *value;      /* U8: a uint8_t */
    size_t len;             /* BLOB only */
} nvs_keep_item_t;

/* Saves all of them or none, now and after a restart, whatever fails and whenever the power goes (REQ-0037, REQ-0055): after an
 * error the old values count, also at the next start (nvs_save.c names the two cases where that cannot be promised). The new ones
 * together, and the old ones together, must be less than 4000 bytes with 64 for each. An old one that cannot have been saved with
 * this (too long by itself, or with a 0 in it) is replaced without keeping it: after an error it can be gone. After an error NVS
 * is closed and opened again, so other tasks can get an error for their own NVS calls at that moment. */
esp_err_t nvs_keep_save(const nvs_keep_item_t *item, int n);
/* For a value that is wanted even if it is only half saved: writes it at once, and nothing is put back. ESP_ERR_TIMEOUT if another
 * save takes longer than wait_ms. */
esp_err_t nvs_keep_put(const nvs_keep_item_t *item, uint32_t wait_ms);
/* The value that counts: what nvs_keep_save() saved must be read with this, not with nvs_get_*(). *len: the size of out, then of
 * the value (STR: with its 0), also if it is too long; NULL for U8. ESP_ERR_NVS_NOT_FOUND, ESP_ERR_NVS_INVALID_LENGTH as from nvs_get_*(). */
esp_err_t nvs_keep_get(const char *ns, const char *key, nvs_keep_kind_t kind, void *out, size_t *len);

/* REQ-0055: the end of every message that a change was refused because it could not be saved. The device cannot tell the causes
 * apart, so there is one advice. */
#define NVS_KEEP_ADVICE "再起動で直らなければ、ファームウェアを書き直してください。"
