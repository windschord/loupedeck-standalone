#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "mqtt_client.h"
#include "actions.h"

static const char *TAG = "act_mqtt";

static esp_mqtt_client_handle_t s_client;
static char s_uri[128];
static SemaphoreHandle_t s_lock;

/* Created once from actions_init() (single-threaded start-up): never lazily from two tasks at the same time. */
esp_err_t actions_mqtt_init(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    return s_lock ? ESP_OK : ESP_ERR_NO_MEM;
}

static bool lock(void)
{
    if (!s_lock) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    return true;
}

esp_err_t actions_mqtt_set_uri(const char *uri)
{
    if (!lock()) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ESP_OK;
    if (uri == NULL) {
        uri = "";
    }
    if (strcmp(uri, s_uri) != 0) {
        if (s_client) {
            esp_mqtt_client_stop(s_client);
            esp_mqtt_client_destroy(s_client);
            s_client = NULL;
        }
        strlcpy(s_uri, uri, sizeof(s_uri));
        if (s_uri[0]) {
            esp_mqtt_client_config_t cfg = { .broker.address.uri = s_uri };
            s_client = esp_mqtt_client_init(&cfg);
            if (!s_client) {
                err = ESP_ERR_NO_MEM;
            } else {
                err = esp_mqtt_client_start(s_client);
                ESP_LOGI(TAG, "mqtt client -> %s (%s)", s_uri, esp_err_to_name(err));
            }
        }
    }
    xSemaphoreGive(s_lock);
    return err;
}

static esp_err_t validate(const cJSON *a, char *err, size_t n)
{
    const cJSON *t = cJSON_GetObjectItem(a, "topic");
    const cJSON *p = cJSON_GetObjectItem(a, "payload");
    const cJSON *q = cJSON_GetObjectItem(a, "qos");
    const cJSON *r = cJSON_GetObjectItem(a, "retain");
    if (!cJSON_IsString(t) || !t->valuestring[0]) {
        strlcpy(err, "mqtt: topic required", n);
        return ESP_ERR_INVALID_ARG;
    }
    if (p && !cJSON_IsString(p)) {
        strlcpy(err, "mqtt: payload must be a string", n);
        return ESP_ERR_INVALID_ARG;
    }
    if (q && (!cJSON_IsNumber(q) || q->valuedouble < 0 || q->valuedouble > 2)) {
        strlcpy(err, "mqtt: qos 0..2", n);
        return ESP_ERR_INVALID_ARG;
    }
    if (r && !cJSON_IsBool(r)) {
        strlcpy(err, "mqtt: retain must be boolean", n);
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

esp_err_t actions_mqtt_publish(const char *topic, const char *payload, int qos, bool retain)
{
    if (!lock()) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (s_client) {
        /* enqueue() is non-blocking: the message is stored and sent once connected. */
        int id = esp_mqtt_client_enqueue(s_client, topic, payload ? payload : "", 0, qos, retain, true);
        err = id >= 0 ? ESP_OK : ESP_FAIL;
    } else {
        ESP_LOGW(TAG, "no mqtt uri configured");
    }
    xSemaphoreGive(s_lock);
    return err;
}

static esp_err_t execute(const cJSON *a)
{
    const cJSON *t = cJSON_GetObjectItem(a, "topic");
    const cJSON *p = cJSON_GetObjectItem(a, "payload");
    const cJSON *q = cJSON_GetObjectItem(a, "qos");
    const cJSON *r = cJSON_GetObjectItem(a, "retain");
    return actions_mqtt_publish(t->valuestring, cJSON_IsString(p) ? p->valuestring : "",
                                cJSON_IsNumber(q) ? (int)q->valuedouble : 0, cJSON_IsTrue(r));
}

const action_type_t ACTION_TYPE_MQTT = { .type = "mqtt", .validate = validate, .execute = execute };
