#include "sd_wait.h"
#include <stdbool.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "loupedeck.h"
#include "script.h"
#include "sd_message.h"

static const char *TAG = "sd_wait";

#define CARD_POLL_MS  2000
#define DRAW_POLL_MS  200
#define BRIGHTNESS    6      /* the default of config.json, which is on the missing card */

static volatile bool s_reconnected;

static void on_connected(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id; (void)data;
    s_reconnected = true;
}

/* *lit: the brightness is set. Only once per connection: it is not acknowledged, so its success would reset the count of
 * missing acknowledgements that makes the driver reconnect. */
static bool draw(sd_message_t message, uint16_t *buf, bool *lit)
{
    ld_info_t info;
    if (ld_get_info(&info) != ESP_OK || (!*lit && ld_set_brightness(BRIGHTNESS) != ESP_OK)) {
        return false;
    }
    *lit = true;
    for (int i = 0; i < info.key_cols * info.key_rows; i++) {
        sd_message_render_key(message, i, info.key_cols, info.key_rows, buf);
        if (ld_draw_key_ex((uint8_t)i, buf, false) != ESP_OK) {
            return false;
        }
    }
    if (ld_has_side_screens()) {    /* they may still show the dials from before the restart */
        memset(buf, 0, LD_SIDE_PIXELS * sizeof(uint16_t));
        for (uint8_t id = LD_KNOB_ID_FIRST; id <= LD_KNOB_ID_LAST; id++) {
            if (ld_draw_side_ex(id, buf, false) != ESP_OK) {
                return false;
            }
        }
    }
    return ld_refresh() == ESP_OK;
}

static uint16_t *s_buf;
static bool s_shown, s_lit;

static void show_init(void)
{
    s_buf = heap_caps_malloc(SD_MESSAGE_KEY_SIZE * SD_MESSAGE_KEY_SIZE * sizeof(uint16_t), MALLOC_CAP_8BIT);
    ESP_ERROR_CHECK(s_buf ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_event_handler_register(LD_EVENT, LD_EVT_CONNECTED, on_connected, NULL));
}

/* Once per connection, and again if s_shown was reset */
static void show(sd_message_t message)
{
    if (s_reconnected) {
        s_reconnected = false;
        s_shown = s_lit = false;
    }
    if (!s_shown && ld_is_connected()) {
        s_shown = draw(message, s_buf, &s_lit);
    }
    vTaskDelay(pdMS_TO_TICKS(DRAW_POLL_MS));
}

/* REQ-0051 */
void old_firmware_wait(const char *why)
{
    ESP_LOGE(TAG, "this firmware is too old for this device: %s. The stored settings were not changed. Flash a newer firmware (docs/UPGRADE.md)", why);
    show_init();
    for (;;) {
        show(SD_MESSAGE_OLD_FIRMWARE);
    }
}

/* REQ-0022, REQ-0023 */
void sd_wait_for_card(storage_state_t state)
{
    script_check_previous_run();
    show_init();
    ESP_LOGE(TAG, "%s: waiting for a card", state == STORAGE_UNREADABLE ? "SD card not readable (FAT32 needed)" : "no SD card, or it cannot be read");
    for (;;) {
        const TickType_t start = xTaskGetTickCount();   /* drawing may take long if the device does not answer */
        while (xTaskGetTickCount() - start < pdMS_TO_TICKS(CARD_POLL_MS)) {
            show(state == STORAGE_UNREADABLE ? SD_MESSAGE_UNREADABLE : SD_MESSAGE_NO_CARD);
        }
        storage_state_t now = storage_mount(NULL);
        if (now == STORAGE_READY) {
            ESP_LOGI(TAG, "SD card found: restarting");
            esp_restart();
        }
        if (now != state) {
            state = now;
            s_shown = false;
        }
    }
}
