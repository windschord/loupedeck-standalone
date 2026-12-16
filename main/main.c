/*
 * Loupedeck-Standalone: standalone network-attached Loupedeck Live controller.
 *
 * Wiring:  Loupedeck (USB) -> ld_* events -> actions (worker task)
 *          config/webui   -> CONFIG_EVENT  -> ui task (redraw)
 */
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "loupedeck.h"
#include "netif_eth.h"
#include "config.h"
#include "actions.h"
#include "render.h"
#include "webui.h"

static const char *TAG = "main";

#define UI_REDRAW (1u << 0)
#define UI_MQTT   (1u << 1)

static TaskHandle_t s_ui_task;

static void ui_notify(uint32_t bits)
{
    if (s_ui_task) {
        xTaskNotify(s_ui_task, bits, eSetBits);
    }
}

static void run_action(cJSON *a)
{
    if (a) {
        actions_submit(a); /* takes ownership; never blocks */
    }
}

/* ------------------------------------------------------------------ event handlers (default event loop task) */

static void on_ld_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    switch (id) {
    case LD_EVT_CONNECTED:
        ui_notify(UI_REDRAW);
        break;
    case LD_EVT_DISCONNECTED:
        ESP_LOGW(TAG, "Loupedeck disconnected");
        break;
    case LD_EVT_BUTTON: {
        const ld_button_evt_t *e = data;
        if (!e->pressed) {
            break;
        }
        if (e->id >= LD_ID_BUTTON_FIRST && e->id <= LD_ID_BUTTON_LAST) {
            run_action(config_dup_button_action(-1, e->id - LD_ID_BUTTON_FIRST));
        } else if (e->id >= LD_ID_KNOB_FIRST && e->id <= LD_ID_KNOB_LAST) {
            run_action(config_dup_knob_action(-1, e->id, CONFIG_KNOB_PRESS));
        }
        break;
    }
    case LD_EVT_KNOB: {
        const ld_knob_evt_t *e = data;
        int n = e->delta < 0 ? -e->delta : e->delta;
        if (n > 4) {
            n = 4;
        }
        for (int i = 0; i < n; i++) {
            run_action(config_dup_knob_action(-1, e->id, e->delta > 0 ? CONFIG_KNOB_CW : CONFIG_KNOB_CCW));
        }
        break;
    }
    case LD_EVT_TOUCH: {
        const ld_touch_evt_t *e = data;
        if (e->phase == LD_TOUCH_START && e->key >= 0) {
            run_action(config_dup_key_action(-1, e->key));
        }
        break;
    }
    default:
        break;
    }
}

static void on_config_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)data;
    ui_notify(id == CONFIG_EVT_RELOADED ? (UI_REDRAW | UI_MQTT) : UI_REDRAW);
}

static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id; (void)data;
    ui_notify(UI_MQTT);
}

/* ------------------------------------------------------------------ ui task: all blocking USB drawing happens here */

static void redraw_all(uint16_t *buf)
{
    ld_info_t info;
    if (ld_get_info(&info) != ESP_OK) {
        return;
    }
    ld_set_brightness((uint8_t)config_brightness());
    for (uint8_t i = 0; i < LD_NUM_BUTTONS; i++) {
        uint8_t r = 0, g = 0, b = 0;
        config_get_button_color(-1, i, &r, &g, &b); /* unset -> off */
        ld_set_button_color(i, r, g, b);
    }
    int nkeys = info.key_cols * info.key_rows;
    for (int i = 0; i < nkeys; i++) {
        config_key_t k;
        config_get_key(-1, i, &k);
        render_key(&k, buf);
        if (ld_draw_key_ex((uint8_t)i, buf, false) != ESP_OK) {
            ESP_LOGW(TAG, "draw key %d failed", i);
            return;
        }
    }
    ld_refresh(); /* VERIFY: a single DRAW after many FRAMEBUFF writes (upstream refreshes per write) */
}

static void ui_task(void *arg)
{
    (void)arg;
    uint16_t *buf = heap_caps_malloc(RENDER_KEY_PIXELS * sizeof(uint16_t), MALLOC_CAP_8BIT);
    if (!buf) {
        ESP_LOGE(TAG, "no memory for key buffer");
        vTaskDelete(NULL);
    }
    for (;;) {
        uint32_t bits = 0;
        xTaskNotifyWait(0, UINT32_MAX, &bits, portMAX_DELAY);
        if (bits & UI_MQTT) {
            char uri[128];
            config_mqtt_uri(uri, sizeof(uri));
            actions_mqtt_set_uri(uri);
        }
        if (bits & UI_REDRAW) {
            redraw_all(buf);
        }
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    ESP_ERROR_CHECK(actions_init());
    config_set_action_validator(actions_validate);
    if (xTaskCreate(ui_task, "ui", 6144, NULL, 4, &s_ui_task) != pdPASS) {
        ESP_LOGE(TAG, "ui task");
        return;
    }
    ESP_ERROR_CHECK(esp_event_handler_register(CONFIG_EVENT, ESP_EVENT_ANY_ID, on_config_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(LD_EVENT, ESP_EVENT_ANY_ID, on_ld_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_ip_event, NULL));

    err = config_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "config_init: %s", esp_err_to_name(err));
    }
    err = netif_eth_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ethernet: %s (continuing without network)", esp_err_to_name(err));
    }
    err = webui_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "webui: %s", esp_err_to_name(err));
    }
    err = ld_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "loupedeck: %s", esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "ready");
}
