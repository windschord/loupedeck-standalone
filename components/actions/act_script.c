#include <string.h>
#include "esp_log.h"
#include "actions.h"

static const char *TAG = "act_script";

/*
 * Fallback stub. The real implementation lives in components/script (script_task.c) and replaces this type
 * via actions_register() in script_init(). Schema: {"type":"script","fn":"name","args":[...]}.
 */

static esp_err_t validate(const cJSON *a, char *err, size_t n)
{
    if (!cJSON_IsString(cJSON_GetObjectItem(a, "fn"))) {
        strlcpy(err, "script: \"fn\" required", n);
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static esp_err_t execute(const cJSON *a)
{
    (void)a;
    ESP_LOGW(TAG, "script engine not installed (stub)");
    return ESP_ERR_NOT_SUPPORTED;
}

const action_type_t ACTION_TYPE_SCRIPT = { .type = "script", .validate = validate, .execute = execute };
