#include <string.h>
#include "esp_log.h"
#include "actions.h"

static const char *TAG = "act_script";

/*
 * EXTENSION POINT (Phase 4, "plan 4"): embedded scripting (Berry / Lua / mJS ...).
 *
 * This type is registered as a stub so that configs containing {"type":"script", ...} validate
 * today. To add a real engine, create a separate component (e.g. components/script_berry) that
 * builds its own `action_type_t` with .type = "script" and calls
 *     actions_register(&my_script_type);
 * from app_main after actions_init(). actions_register() replaces an existing type of the same
 * name, so this stub is overridden without touching any other code.
 *
 * Suggested action schema: {"type":"script","code":"<source>"} or {"type":"script","file":"x.be"}
 * (files under /data/scripts). execute() runs on the action worker task, so it may block, but long
 * running scripts should enforce their own timeout.
 */

static esp_err_t validate(const cJSON *a, char *err, size_t n)
{
    const cJSON *code = cJSON_GetObjectItem(a, "code");
    const cJSON *file = cJSON_GetObjectItem(a, "file");
    if (!cJSON_IsString(code) && !cJSON_IsString(file)) {
        strlcpy(err, "script: need \"code\" or \"file\"", n);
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
