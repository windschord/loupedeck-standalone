#include "storage.h"
#include <errno.h>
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
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sdkconfig.h"
#include "sdmmc_cmd.h"

static const char *TAG = "storage";

#define SD_POWER_OFF_MS 100   /* long enough for the card to lose its state (a warm restart does not reset the card) */
#define SD_POWER_ON_MS  50
#define SD_MAX_FILES    8
#define LOST_RESTART_US (1000 * 1000)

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

static esp_err_t io_power_init(void)
{
#if CONFIG_LDP_SD_LDO_CHAN >= 0
    if (!s_io_power) {
        const sd_pwr_ctrl_ldo_config_t cfg = { .ldo_chan_id = CONFIG_LDP_SD_LDO_CHAN };
        return sd_pwr_ctrl_new_on_chip_ldo(&cfg, &s_io_power);
    }
#endif
    return ESP_OK;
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

        const esp_vfs_fat_mount_config_t mount = {
            .format_if_mount_failed = false,        /* the card may hold data of the user */
            .max_files = SD_MAX_FILES,
            .disk_status_check_enable = true,       /* a pulled card fails at once instead of running into timeouts */
        };
        err = esp_vfs_fat_sdmmc_mount(STORAGE_MOUNT_POINT, &host, &slot, &mount, &s_card);
    }
    if (err_out) {
        *err_out = err;
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "SD card '%s' mounted at %s", s_card->cid.name, STORAGE_MOUNT_POINT);
        return STORAGE_READY;
    }
    s_card = NULL;
    /* esp_vfs_fat_sdmmc_mount() reports every failure of the file system step (f_mount) as ESP_FAIL: by then the card has
     * answered. A missing card ends in a timeout during card init. */
    return err == ESP_FAIL ? STORAGE_UNREADABLE : STORAGE_NO_CARD;
}
