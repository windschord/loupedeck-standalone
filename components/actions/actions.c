#include <string.h>
#include "freertos/FreeRTOS.h"
#include <stdlib.h>
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "actions.h"

static const char *TAG = "actions";

#define MAX_TYPES    12   /* http mqtt wol page script pc + room for extensions */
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

/* REQ-0004: execute an action (http / mqtt / wol / page / script) */
esp_err_t actions_execute_sync(const cJSON *a)
{
    const action_type_t *t = find_type(a);
    if (!t) {
        return ESP_ERR_NOT_FOUND;
    }
    return t->execute(a);
}

static void tell_queued(const cJSON *a, bool on)
{
    const action_type_t *t = find_type(a);
    if (t && t->queued) {
        t->queued(a, on);
    }
}

/*
 * Queue item. Fire-and-forget actions own their cJSON (done == NULL, refs == 1). A bounded-wait caller
 * (actions_execute_bounded) shares the job with the worker (refs == 2): whoever releases last frees it, so a
 * caller that gave up after a timeout never leaves a dangling pointer for the worker.
 */
typedef struct {
    cJSON *a;
    SemaphoreHandle_t done;
    volatile esp_err_t result;
    int refs;
} job_t;

static void job_release(job_t *j)
{
    if (__atomic_sub_fetch(&j->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        cJSON_Delete(j->a);
        if (j->done) {
            vSemaphoreDelete(j->done);
        }
        free(j);
    }
}

esp_err_t actions_submit(cJSON *a)
{
    if (!a) {
        return ESP_ERR_INVALID_ARG;
    }
    job_t *j = calloc(1, sizeof(*j));
    if (!j) {
        cJSON_Delete(a);
        return ESP_ERR_NO_MEM;
    }
    j->a = a;
    j->refs = 1;
    tell_queued(a, true);   /* before the worker can be done with it */
    if (!s_queue || xQueueSend(s_queue, &j, 0) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, action dropped");
        tell_queued(a, false);
        job_release(j);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t actions_execute_bounded(const cJSON *a, uint32_t wait_ms)
{
    if (!a || !s_queue) {
        return ESP_ERR_INVALID_STATE;
    }
    job_t *j = calloc(1, sizeof(*j));
    if (!j) {
        return ESP_ERR_NO_MEM;
    }
    j->a = cJSON_Duplicate(a, true);
    j->done = xSemaphoreCreateBinary();
    j->refs = 2; /* caller + worker */
    if (!j->a || !j->done) {
        j->refs = 1;
        job_release(j);
        return ESP_ERR_NO_MEM;
    }
    tell_queued(j->a, true);
    if (xQueueSend(s_queue, &j, 0) != pdTRUE) {
        tell_queued(j->a, false);
        j->refs = 1;
        job_release(j);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t r = ESP_ERR_TIMEOUT;
    if (xSemaphoreTake(j->done, pdMS_TO_TICKS(wait_ms)) == pdTRUE) {
        r = j->result;
    }
    job_release(j);
    return r;
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        job_t *j = NULL;
        if (xQueueReceive(s_queue, &j, portMAX_DELAY) == pdTRUE && j) {
            esp_err_t r = actions_execute_sync(j->a);
            tell_queued(j->a, false);
            if (r != ESP_OK) {
                const cJSON *t = cJSON_GetObjectItem(j->a, "type");
                ESP_LOGW(TAG, "action '%s' failed: %s", cJSON_IsString(t) ? t->valuestring : "?", esp_err_to_name(r));
            }
            if (j->done) {
                j->result = r;
                xSemaphoreGive(j->done);
            }
            job_release(j);
        }
    }
}

esp_err_t actions_init(void)
{
    if (s_queue) {
        return ESP_ERR_INVALID_STATE;
    }
    s_queue = xQueueCreate(QUEUE_LEN, sizeof(job_t *));
    if (!s_queue) {
        return ESP_ERR_NO_MEM;
    }
    if (actions_mqtt_init() != ESP_OK) { /* creates the MQTT mutex up front (no lazy creation race) */
        return ESP_ERR_NO_MEM;
    }
    actions_register(&ACTION_TYPE_HTTP);
    actions_register(&ACTION_TYPE_MQTT);
    actions_register(&ACTION_TYPE_WOL);
    actions_register(&ACTION_TYPE_PAGE);
    actions_register(&ACTION_TYPE_SCRIPT);
    actions_register(&ACTION_TYPE_PC);
    if (xTaskCreate(worker, "act_worker", 12288, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
