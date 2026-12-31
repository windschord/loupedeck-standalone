#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "mqtt_client.h"
#include "actions.h"
#include "config.h"
#include "mqtt_value.h"

static const char *TAG = "act_mqtt";

static esp_mqtt_client_handle_t s_client;
static char s_uri[128];
static SemaphoreHandle_t s_lock;        /* the client and s_uri; never taken in on_event() (esp_mqtt_client_stop() waits for that task) */

/* The values for the side screens. s_vlock is held for a moment only, never across a call of the client. */
static SemaphoreHandle_t s_vlock;
static mqtt_values_t s_values;
static bool s_online;                   /* connected, and the topics are being asked for */
static void (*s_on_value)(void);

/* The server is noticed as gone after this time at most; until then a number may be old (REQ-0065) */
#define KEEPALIVE_S 30

/* Created once from actions_init() (single-threaded start-up): never lazily from two tasks at the same time. */
esp_err_t actions_mqtt_init(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    if (!s_vlock) {
        s_vlock = xSemaphoreCreateMutex();
    }
    return s_lock && s_vlock ? ESP_OK : ESP_ERR_NO_MEM;
}

/* ------------------------------------------------------------------ values that arrive (REQ-0065) */

void actions_mqtt_on_value(void (*cb)(void))
{
    s_on_value = cb;
}

static void tell(bool changed)
{
    if (changed && s_on_value) {
        s_on_value();
    }
}

static void forget_values(void)
{
    xSemaphoreTake(s_vlock, portMAX_DELAY);
    s_online = false;
    const bool had = mqtt_values_forget(&s_values);
    xSemaphoreGive(s_vlock);
    tell(had);
}

/* Ask the server for every topic it was not asked for yet. It runs in the MQTT task when a connection begins, and in the task that
 * changes the settings; both at the same time do no harm. A failure (the network, no memory) ends the connection: the next one asks for all of them again. */
static void subscribe_new(esp_mqtt_client_handle_t client)
{
    char topic[CONFIG_VALUE_TOPIC_LEN];
    for (;;) {
        xSemaphoreTake(s_vlock, portMAX_DELAY);
        const bool more = mqtt_values_ask_next(&s_values, topic);
        xSemaphoreGive(s_vlock);
        if (!more) {
            return;
        }
        if (esp_mqtt_client_subscribe(client, topic, 0) < 0) {
            ESP_LOGW(TAG, "cannot subscribe to %s", topic);
            esp_mqtt_client_disconnect(client);     /* only asks the MQTT task to do it */
            return;
        }
    }
}

/* A message of a topic no knob shows any more: end the subscription here, where it does not keep the screens waiting */
static void unsubscribe_unwanted(const esp_mqtt_event_t *e)
{
    char topic[CONFIG_VALUE_TOPIC_LEN];
    if (!e->topic || e->topic_len <= 0 || (size_t)e->topic_len >= sizeof(topic)) {
        return;
    }
    memcpy(topic, e->topic, (size_t)e->topic_len);
    topic[e->topic_len] = 0;
    xSemaphoreTake(s_vlock, portMAX_DELAY);
    const bool wanted = mqtt_values_has_topic(&s_values, topic);
    xSemaphoreGive(s_vlock);
    if (!wanted) {
        esp_mqtt_client_unsubscribe(e->client, topic);
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    const esp_mqtt_event_t *e = data;
    bool changed;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        xSemaphoreTake(s_vlock, portMAX_DELAY);
        s_online = true;
        mqtt_values_ask_all(&s_values);     /* a new connection knows no subscriptions */
        xSemaphoreGive(s_vlock);
        subscribe_new(e->client);
        break;
    case MQTT_EVENT_SUBSCRIBED:
        if (e->error_handle && e->error_handle->error_type == MQTT_ERROR_TYPE_SUBSCRIBE_FAILED) {
            ESP_LOGW(TAG, "the server refused a topic of a knob");
        }
        break;
    case MQTT_EVENT_DISCONNECTED:
        forget_values();
        break;
    case MQTT_EVENT_DATA:
        xSemaphoreTake(s_vlock, portMAX_DELAY);
        changed = mqtt_values_feed(&s_values, e->topic, (size_t)e->topic_len, e->data, (size_t)e->data_len, (size_t)e->current_data_offset,
                                   (size_t)e->total_data_len);
        xSemaphoreGive(s_vlock);
        tell(changed);
        unsubscribe_unwanted(e);
        break;
    default:
        break;
    }
}

bool actions_mqtt_value(const char *topic, const char *field, double *out)
{
    if (!s_vlock) {
        return false;
    }
    xSemaphoreTake(s_vlock, portMAX_DELAY);
    const bool known = mqtt_values_get(&s_values, topic, field, out);
    xSemaphoreGive(s_vlock);
    return known;
}

static bool lock(void)
{
    if (!s_lock) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    return true;
}

esp_err_t actions_mqtt_watch_config(void)
{
    const int pages = config_page_count();
    size_t max = 0;
    config_knob_source_t src;
    for (int p = 0; p < pages; p++) {
        for (int k = 1; k <= CONFIG_KNOB_SLOTS; k++) {
            max += config_get_knob_source(p, k, &src);
        }
    }
    mqtt_values_t now = { 0 };
    if (max && !(now.v = calloc(max, sizeof(*now.v)))) {
        return ESP_ERR_NO_MEM;
    }
    for (int p = 0; p < pages; p++) {
        for (int k = 1; k <= CONFIG_KNOB_SLOTS && now.n < max; k++) {
            if (config_get_knob_source(p, k, &src)) {
                mqtt_values_add(&now, src.topic, src.field);
            }
        }
    }
    if (!lock()) {
        mqtt_values_free(&now);
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_vlock, portMAX_DELAY);
    mqtt_values_keep(&now, &s_values);
    mqtt_values_t old = s_values;
    s_values = now;
    const bool online = s_client && s_online;     /* else the connection will ask, from the new table */
    xSemaphoreGive(s_vlock);
    if (online) {
        subscribe_new(s_client);
    }
    xSemaphoreGive(s_lock);
    mqtt_values_free(&old);
    return ESP_OK;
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
            forget_values();    /* stopping does not always tell on_event() */
        }
        strlcpy(s_uri, uri, sizeof(s_uri));
        if (s_uri[0]) {
            esp_mqtt_client_config_t cfg = { .broker.address.uri = s_uri, .session.keepalive = KEEPALIVE_S };
            s_client = esp_mqtt_client_init(&cfg);
            if (!s_client) {
                err = ESP_ERR_NO_MEM;
            } else {
                esp_mqtt_client_register_event(s_client, MQTT_EVENT_ANY, on_event, NULL);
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
