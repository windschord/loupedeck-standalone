#include "storage.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "diskio_impl.h"        /* after esp_vfs_fat.h: needs the types of ff.h */
#include "diskio_sdmmc.h"
#include "sd_pwr_ctrl.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sdkconfig.h"
#include "sdmmc_cmd.h"

static const char *TAG = "storage";

#define SD_POWER_OFF_MS 100   /* long enough for the card to lose its state (a warm restart does not reset the card) */
#define SD_POWER_ON_MS  50
#define SD_IO_MV        3300
#define SD_MAX_FILES    8
#define LOST_RESTART_US (1000 * 1000)
#define AUTOSAVE_RETRY_MS 30000     /* e.g. card full: do not hammer it */

static sdmmc_card_t *s_card;                /* non-NULL: mounted */
static sd_pwr_ctrl_handle_t s_io_power;     /* on-chip LDO of the SD I/O pins; created once */

static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_lock;            /* created by the first storage_mount(), before any other task uses files */

void storage_lock(void) { xSemaphoreTakeRecursive(s_lock, portMAX_DELAY); }
void storage_unlock(void) { xSemaphoreGiveRecursive(s_lock); }

uint64_t storage_free_bytes(void)
{
    uint64_t total = 0, left = 0;
    return esp_vfs_fat_info(STORAGE_MOUNT_POINT, &total, &left) == ESP_OK ? left : 0;
}

static void restart_cb(void *arg)
{
    (void)arg;
    esp_restart();
}

/* REQ-0025: a pulled card is noticed by a failing access */
void storage_io_failed(const char *what)
{
    int e = errno;
    esp_err_t err = s_card ? sdmmc_get_status(s_card) : ESP_ERR_INVALID_STATE;
    ESP_LOGE(TAG, "%s failed (%s); card: %s", what, strerror(e), esp_err_to_name(err));
    if (err == ESP_OK) {
        return;     /* the card is there (full, write protected, ...): the caller reports the error */
    }
    static esp_timer_handle_t s_timer;
    storage_lock();
    if (!s_timer) {
        const esp_timer_create_args_t ta = { .callback = restart_cb, .name = "sd_lost" };
        if (esp_timer_create(&ta, &s_timer) != ESP_OK || esp_timer_start_once(s_timer, LOST_RESTART_US) != ESP_OK) {
            esp_restart();
        }
    }
    storage_unlock();
}

static void autosave_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(STORAGE_AUTOSAVE_MS));
        if (!storage_autosave_run()) {
            vTaskDelay(pdMS_TO_TICKS(AUTOSAVE_RETRY_MS));
        }
    }
}

esp_err_t storage_autosave_start(void)
{
    return xTaskCreate(autosave_task, "autosave", 4096, NULL, 1, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

static esp_err_t io_power_init(void)
{
#if CONFIG_LDP_SD_LDO_CHAN >= 0
    if (!s_io_power) {
        const sd_pwr_ctrl_ldo_config_t cfg = { .ldo_chan_id = CONFIG_LDP_SD_LDO_CHAN };
        esp_err_t err = sd_pwr_ctrl_new_on_chip_ldo(&cfg, &s_io_power);
        if (err != ESP_OK) {
            return err;
        }
    }
    /* The LDO also feeds the pad of the power switch: without the full voltage "off" would not turn the P-MOSFET off. */
    return sd_pwr_ctrl_set_io_voltage(s_io_power, SD_IO_MV);
#else
    return ESP_OK;
#endif
}

static esp_err_t card_power_cycle(void)
{
#if CONFIG_LDP_SD_PWR_GPIO >= 0
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_LDP_SD_PWR_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        return err;
    }
    gpio_set_level(CONFIG_LDP_SD_PWR_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(SD_POWER_OFF_MS));
    gpio_set_level(CONFIG_LDP_SD_PWR_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(SD_POWER_ON_MS));
#endif
    return ESP_OK;
}

static bool is_fat_boot_sector(const uint8_t *b)
{
    const uint32_t cluster = b[13], fats = b[16], reserved = b[14] | b[15] << 8;
    return b[510] == 0x55 && b[511] == 0xAA && (b[0] == 0xEB || b[0] == 0xE9 || b[0] == 0xE8) &&
           (b[11] | b[12] << 8) == 512 && cluster != 0 && (cluster & (cluster - 1)) == 0 && reserved != 0 &&
           (fats == 1 || fats == 2);
}

/* f_mount() does not say reliably why it failed: FatFs takes any boot sector without FAT for a partition table, follows the
 * four addresses in it and returns the result of the last one. A read error of the first partition can end as
 * FR_NO_FILESYSTEM, and garbage addresses in an exFAT or NTFS boot sector as FR_DISK_ERR. So look at the same sectors.
 * True only if all of them were read and none belongs to a FAT file system. */
static bool surely_no_fat(sdmmc_card_t *card)
{
    uint8_t *b = malloc(card->csd.sector_size);
    bool ok = b && sdmmc_read_sectors(card, b, 0, 1) == ESP_OK && !is_fat_boot_sector(b);
    uint32_t lba[4] = { 0 };
    for (int i = 0; ok && b[510] == 0x55 && b[511] == 0xAA && i < 4; i++) {
        const uint8_t *e = b + 446 + i * 16;
        if (e[4] == 0xEE) {
            ESP_LOGW(TAG, "GPT partition table: only MBR (or no partition table) is supported");
        }
        lba[i] = e[8] | e[9] << 8 | e[10] << 16 | (uint32_t)e[11] << 24;    /* like FatFs: whatever the type is */
    }
    for (int i = 0; ok && i < 4; i++) {
        ok = lba[i] == 0 || lba[i] >= (uint32_t)card->csd.capacity ||
             (sdmmc_read_sectors(card, b, lba[i], 1) == ESP_OK && !is_fat_boot_sector(b));
    }
    free(b);
    return ok;
}

/* The file system half of esp_vfs_fat_sdmmc_mount(), which reports every f_mount() error as ESP_FAIL. We must tell "not FAT"
 * (the user is asked to format the card) from "could not be read" (the card may be perfectly fine). */
static esp_err_t mount_fat(sdmmc_card_t *card, FRESULT *res)
{
    BYTE pdrv = FF_DRV_NOT_USED;
    if (ff_diskio_get_drive(&pdrv) != ESP_OK || pdrv == FF_DRV_NOT_USED) {
        return ESP_ERR_NO_MEM;
    }
    ff_diskio_register_sdmmc(pdrv, card);
    ff_sdmmc_set_disk_status_check(pdrv, true);     /* a pulled card fails at once instead of running into timeouts */

    const char drv[3] = { (char)('0' + pdrv), ':', 0 };
    const esp_vfs_fat_conf_t conf = { .base_path = STORAGE_MOUNT_POINT, .fat_drive = drv, .max_files = SD_MAX_FILES };
    FATFS *fs = NULL;
    esp_err_t err = esp_vfs_fat_register_cfg(&conf, &fs);
    if (err == ESP_OK) {
        *res = f_mount(fs, drv, 1);     /* never f_mkfs(): the card may hold data of the user */
        if (*res == FR_NO_FILESYSTEM || *res == FR_DISK_ERR) {
            *res = surely_no_fat(card) ? FR_NO_FILESYSTEM : FR_DISK_ERR;
        }
        if (*res == FR_OK) {
            return ESP_OK;
        }
        err = ESP_FAIL;
        f_mount(NULL, drv, 0);
        esp_vfs_fat_unregister_path(STORAGE_MOUNT_POINT);
    }
    ff_diskio_unregister(pdrv);
    return err;
}

/* REQ-0022: mount the SD card, never format it */
storage_state_t storage_mount(esp_err_t *err_out)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateRecursiveMutexStatic(&s_lock_buf);
    }
    if (s_card) {
        if (err_out) {
            *err_out = ESP_OK;
        }
        return STORAGE_READY;
    }
    static sdmmc_card_t card;       /* referenced by the disk driver as long as the card is mounted */
    FRESULT res = FR_OK;
    esp_err_t err = io_power_init();
    if (err == ESP_OK) {
        err = card_power_cycle();
    }
    if (err == ESP_OK) {
        sdmmc_host_t host = SDMMC_HOST_DEFAULT();
        host.slot = SDMMC_HOST_SLOT_1;              /* GPIO matrix; the UHS-I modes of slot 0 are not used */
        host.max_freq_khz = SDMMC_FREQ_DEFAULT;     /* 20 MHz: the files are small, signal margin matters more */
        host.pwr_ctrl_handle = s_io_power;

        sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
        slot.width = 4;
        slot.clk = CONFIG_LDP_SD_CLK_GPIO;
        slot.cmd = CONFIG_LDP_SD_CMD_GPIO;
        slot.d0 = CONFIG_LDP_SD_D0_GPIO;
        slot.d1 = CONFIG_LDP_SD_D1_GPIO;
        slot.d2 = CONFIG_LDP_SD_D2_GPIO;
        slot.d3 = CONFIG_LDP_SD_D3_GPIO;
        slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;   /* in addition to the board's 51k */

        err = sdmmc_host_init();
        if (err == ESP_OK) {
            err = sdmmc_host_init_slot(host.slot, &slot);
            if (err == ESP_OK) {
                err = sdmmc_card_init(&host, &card);
            }
            if (err == ESP_OK) {
                err = mount_fat(&card, &res);
            }
            if (err != ESP_OK) {
                sdmmc_host_deinit_slot(host.slot);      /* the last slot also stops the host */
            }
        }
    }
    if (err_out) {
        *err_out = err;
    }
    if (err == ESP_OK) {
        s_card = &card;
        ESP_LOGI(TAG, "SD card '%s' mounted at %s", s_card->cid.name, STORAGE_MOUNT_POINT);
        return STORAGE_READY;
    }
    if (res != FR_OK) {
        ESP_LOGW(TAG, "f_mount: %d", res);
    }
    /* Only a card whose sectors were read and hold no FAT is "unreadable". Everything else (no answer, bad contact, read
     * errors) is a matter of inserting the card properly. */
    return res == FR_NO_FILESYSTEM ? STORAGE_UNREADABLE : STORAGE_NO_CARD;
}
