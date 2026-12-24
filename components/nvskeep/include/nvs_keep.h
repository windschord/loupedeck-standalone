#pragma once
#include "esp_err.h"

/* NVS holds what the user registered: the password, API tokens and service links. ESP-IDF's usual answer to "no free pages"
 * is to erase all of it. Here nothing is lost (REQ-0037): the entries are written again into an erased partition, which makes
 * room, with a complete copy in the partition nvs_keep until that is done. */
typedef enum {
    NVS_KEEP_AS_IS,         /* nothing to repair, or an interrupted repair goes on at the next boot: NVS can be used, but entries may be missing */
    NVS_KEEP_REPAIRED,      /* there was no free page; now there is, and all entries are back */
    NVS_KEEP_READ_ONLY,     /* it could not be repaired: everything can be read, but not changed. Tried again at the next boot */
} nvs_keep_result_t;

/* Instead of nvs_flash_init(), before anything else opens NVS. ESP_ERR_NVS_NO_FREE_PAGES is not returned; other errors are those
 * of nvs_flash_init(), and NVS is then unchanged. */
esp_err_t nvs_keep_init(nvs_keep_result_t *result);
