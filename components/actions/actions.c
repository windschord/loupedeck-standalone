#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "actions.h"

static const char *TAG = "actions";

#define MAX_TYPES    12
#define QUEUE_LEN    16

static const action_type_t *s_types[MAX_TYPES];
static QueueHandle_t s_queue;

esp_err_t actions_register(const action_type_t *t)
{
    if (!t || !t->type || !t->execute) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < MAX_TYPES; i++) {
        if (s_types[i] && strcmp(s_types[i]->type, t->type) == 0) {
            s_types[i] = t; /* replace */
            return ESP_OK;
        }
    }
    for (int i = 0; i < MAX_TYPES; i++) {
        if (!s_types[i]) {
            s_types[i] = t;
            return ESP_OK;
        }
    }
    return ESP_ERR_NO_MEM;
}

static const action_type_t *find_type(const cJSON *a)
{
    const cJSON *t = cJSON_GetObjectItem(a, "type");
    if (!cJSON_IsString(t)) {
        return NULL;
    }
    for (int i = 0; i < MAX_TYPES; i++) {
        if (s_types[i] && strcmp(s_types[i]->type, t->valuestring) == 0) {
            return s_types[i];
        }
    }
    return NULL;
}

esp_err_t actions_validate(const cJSON *a, char *err, size_t err_len)
{
    if (err && err_len) {
        err[0] = 0;
    }
    const action_type_t *t = find_type(a);
    if (!t) {
        if (err && err_len) {
            strlcpy(err, "unknown or missing action type", err_len);
        }
        return ESP_ERR_NOT_FOUND;
    }
    return t->validate ? t->validate(a, err, err_len) : ESP_OK;
}

esp_err_t actions_execute_sync(const cJSON *a)
{
    const action_type_t *t = find_type(a);
    if (!t) {
        return ESP_ERR_NOT_FOUND;
    }
    return t->execute(a);
}

esp_err_t actions_submit(cJSON *a)
{
    if (!a) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_queue || xQueueSend(s_queue, &a, 0) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, action dropped");
        cJSON_Delete(a);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        cJSON *a = NULL;
        if (xQueueReceive(s_queue, &a, portMAX_DELAY) == pdTRUE && a) {
            esp_err_t r = actions_execute_sync(a);
            if (r != ESP_OK) {
                const cJSON *t = cJSON_GetObjectItem(a, "type");
                ESP_LOGW(TAG, "action '%s' failed: %s", cJSON_IsString(t) ? t->valuestring : "?", esp_err_to_name(r));
            }
            cJSON_Delete(a);
        }
    }
}

esp_err_t actions_init(void)
{
    if (s_queue) {
        return ESP_ERR_INVALID_STATE;
    }
    s_queue = xQueueCreate(QUEUE_LEN, sizeof(cJSON *));
    if (!s_queue) {
        return ESP_ERR_NO_MEM;
    }
    actions_register(&ACTION_TYPE_HTTP);
    actions_register(&ACTION_TYPE_MQTT);
    actions_register(&ACTION_TYPE_WOL);
    actions_register(&ACTION_TYPE_PAGE);
    actions_register(&ACTION_TYPE_SCRIPT);
    if (xTaskCreate(worker, "act_worker", 8192, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
