#pragma once
#include <stdbool.h>
#include "esp_err.h"

/* NVS holds what the user registered: the password, API tokens and service links. ESP-IDF's usual answer to "no free pages"
 * is to erase all of it. Here nothing is lost (REQ-0037): the entries are written again into an erased partition, which makes
 * room, with a complete copy in the partition nvs_keep until that is done. */
typedef enum {
    NVS_KEEP_AS_IS,         /* nothing to repair */
    NVS_KEEP_REPAIRED,      /* there was no free page; now there is, and all entries are back */
    NVS_KEEP_READ_ONLY,     /* it could not be repaired: everything can be read, but not changed. Tried again at the next boot */
} nvs_keep_result_t;

/* Instead of nvs_flash_init(), before anything else opens NVS. ESP_ERR_NVS_NO_FREE_PAGES is not returned; other errors are those
 * of nvs_flash_init(), or ESP_FAIL when an interrupted repair finds that NVS, or the mark that it was done, cannot be read; nothing is lost then. */
esp_err_t nvs_keep_init(nvs_keep_result_t *result);
/* True if nvs_keep_init() ended with NVS_KEEP_READ_ONLY: until the next restart every change is refused (ESP_ERR_NVS_READ_ONLY). */
bool nvs_keep_read_only(void);

/* REQ-0055: the end of every message that a change was refused because it could not be saved. The device cannot tell the causes
 * apart, so there is one advice. */
#define NVS_KEEP_ADVICE "再起動で直らなければ、ファームウェアを書き直してください。"
