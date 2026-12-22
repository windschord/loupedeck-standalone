#include "flash_migrate.h"
#include <dirent.h>
#include <stdio.h>
#include <sys/stat.h>
#include "config.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "storage.h"

static const char *TAG = "migrate";
static const char *const PART_LABEL = "littlefs";
#define FLASH_DIR "/flash"

static esp_err_t copy_dir(const char *sub)
{
    char from[STORAGE_PATH_MAX], to[STORAGE_PATH_MAX];
    snprintf(from, sizeof(from), FLASH_DIR "/%s", sub);
    DIR *d = opendir(from);
    if (!d) {
        return ESP_OK;      /* never used */
    }
    esp_err_t err = ESP_OK;
    struct dirent *e;
    while (err == ESP_OK && (e = readdir(d)) != NULL) {
        if (e->d_type != DT_REG) {
            continue;
        }
        if (snprintf(from, sizeof(from), FLASH_DIR "/%s/%s", sub, e->d_name) >= (int)sizeof(from) ||
            snprintf(to, sizeof(to), STORAGE_DATA_DIR "/%s/%s", sub, e->d_name) >= (int)sizeof(to)) {
            continue;       /* no file of ours has such a long name */
        }
        err = storage_copy_file(from, to);
        ESP_LOGI(TAG, "%s -> %s: %s", from, to, esp_err_to_name(err));
    }
    closedir(d);
    return err;
}

/* REQ-0026: take over the settings of an older firmware from the flash */
esp_err_t flash_migrate_to_card(bool *found)
{
    *found = false;
    const esp_vfs_littlefs_conf_t conf = {
        .base_path = FLASH_DIR,
        .partition_label = PART_LABEL,
        .format_if_mount_failed = false,
        .read_only = true,
    };
    if (esp_vfs_littlefs_register(&conf) != ESP_OK) {
        return ESP_OK;      /* new device: the partition was never formatted */
    }
    struct stat st;
    esp_err_t err = ESP_OK;
    if (stat(FLASH_DIR "/config.json", &st) == 0) {
        *found = true;
        static const char *const subs[] = { "icons", "fonts", "scripts" };
        for (size_t i = 0; err == ESP_OK && i < sizeof(subs) / sizeof(subs[0]); i++) {
            err = copy_dir(subs[i]);
        }
        if (err == ESP_OK) {
            err = storage_copy_file(FLASH_DIR "/config.json", CONFIG_FILE_PATH);
        }
    }
    esp_vfs_littlefs_unregister(PART_LABEL);
    return err;
}
