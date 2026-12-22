#include "flash_migrate.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "config.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "storage.h"

static const char *TAG = "migrate";
static const char *const PART_LABEL = "littlefs";
#define FLASH_DIR "/flash"

/* True if the first two erase blocks are all 0xFF: never written, i.e. a device without an older firmware. */
static bool partition_is_blank(void)
{
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, PART_LABEL);
    if (!p) {
        return true;        /* nothing to take over */
    }
    uint8_t buf[256];
    for (size_t off = 0; off < 8192 && off < p->size; off += sizeof(buf)) {
        if (esp_partition_read(p, off, buf, sizeof(buf)) != ESP_OK) {
            return false;
        }
        for (size_t i = 0; i < sizeof(buf); i++) {
            if (buf[i] != 0xff) {
                return false;
            }
        }
    }
    return true;
}

/* FAT does not distinguish Lib.be and lib.be, the flash did. True if an entry before `name` differs only in case. */
static bool case_clash(const char *dir, const char *name)
{
    bool clash = false;
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && !clash && (e = readdir(d)) != NULL && strcmp(e->d_name, name) != 0) {
        clash = strcasecmp(e->d_name, name) == 0;
    }
    if (d) {
        closedir(d);
    }
    return clash;
}

static bool ends_with(const char *s, const char *end)
{
    size_t n = strlen(s), e = strlen(end);
    return n >= e && strcmp(s + n - e, end) == 0;
}

static esp_err_t copy_dir(const char *sub, int *skipped)
{
    char dir[32], from[STORAGE_PATH_MAX], to[STORAGE_PATH_MAX];
    snprintf(dir, sizeof(dir), FLASH_DIR "/%s", sub);
    DIR *d = opendir(dir);
    if (!d) {
        return errno == ENOENT ? ESP_OK : ESP_FAIL;     /* ENOENT: never used */
    }
    esp_err_t err = ESP_OK;
    struct dirent *e;
    while (err == ESP_OK) {
        errno = 0;
        e = readdir(d);
        if (!e) {
            err = errno == 0 ? ESP_OK : ESP_FAIL;
            break;
        }
        if (e->d_type != DT_REG || ends_with(e->d_name, STORAGE_TMP_SUFFIX)) {
            continue;       /* .tmp: an upload that the old firmware did not finish */
        }
        if (snprintf(from, sizeof(from), FLASH_DIR "/%s/%s", sub, e->d_name) >= (int)sizeof(from) ||
            snprintf(to, sizeof(to), STORAGE_DATA_DIR "/%s/%s", sub, e->d_name) >= (int)sizeof(to)) {
            continue;       /* no file of ours has such a long name */
        }
        if (case_clash(dir, e->d_name)) {
            ESP_LOGW(TAG, "%s not copied: the SD card already holds this name in another case", from);
            (*skipped)++;
            continue;
        }
        struct stat st;
        if (stat(to, &st) == 0 && st.st_size > 0) {
            continue;       /* from an earlier attempt, or newer: the user put it there */
        }
        err = storage_copy_file(from, to);
        ESP_LOGI(TAG, "%s -> %s: %s", from, to, esp_err_to_name(err));
    }
    closedir(d);
    return err;
}

/* REQ-0026: take over the settings of an older firmware from the flash */
esp_err_t flash_migrate_to_card(bool *found, int *skipped)
{
    *found = false;
    *skipped = 0;
    const esp_vfs_littlefs_conf_t conf = {
        .base_path = FLASH_DIR,
        .partition_label = PART_LABEL,
        .format_if_mount_failed = false,
        .read_only = true,
    };
    if (partition_is_blank()) {
        return ESP_OK;      /* new device: the partition was never formatted */
    }
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {    /* transient read glitches happen: one retry */
        vTaskDelay(pdMS_TO_TICKS(300));
        err = esp_vfs_littlefs_register(&conf);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the internal flash holds data that cannot be mounted: %s", esp_err_to_name(err));
        return err;
    }
    struct stat st;
    if (stat(FLASH_DIR "/config.json", &st) == 0) {
        *found = true;
        static const char *const subs[] = { "icons", "fonts", "scripts" };
        for (size_t i = 0; err == ESP_OK && i < sizeof(subs) / sizeof(subs[0]); i++) {
            err = copy_dir(subs[i], skipped);
        }
        if (err == ESP_OK && stat(STORAGE_DATA_DIR "/pclink.tok", &st) != 0) {  /* PC pairing, if there is one (components/pclink) */
            err = storage_copy_file(FLASH_DIR "/pclink.tok", STORAGE_DATA_DIR "/pclink.tok");
            err = err == ESP_ERR_NOT_FOUND ? ESP_OK : err;
        }
        if (err == ESP_OK) {        /* last: it says that everything was copied */
            err = storage_copy_file(FLASH_DIR "/config.json", CONFIG_FILE_PATH);
        }
    } else if (errno != ENOENT) {
        err = ESP_FAIL;
    }
    esp_vfs_littlefs_unregister(PART_LABEL);
    return err;
}
