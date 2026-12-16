#include <string.h>
#include "config.h"
#include "actions.h"

/* {"type":"page","page":<index|name>}  or  {"type":"page","delta":+1|-1} (wraps around) */

static esp_err_t validate(const cJSON *a, char *err, size_t n)
{
    const cJSON *p = cJSON_GetObjectItem(a, "page");
    const cJSON *d = cJSON_GetObjectItem(a, "delta");
    if (!(cJSON_IsNumber(p) || cJSON_IsString(p) || cJSON_IsNumber(d))) {
        strlcpy(err, "page: need \"page\" (index/name) or \"delta\"", n);
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static esp_err_t execute(const cJSON *a)
{
    const cJSON *p = cJSON_GetObjectItem(a, "page");
    const cJSON *d = cJSON_GetObjectItem(a, "delta");
    if (cJSON_IsNumber(p)) {
        return config_set_active_page((int)p->valuedouble);
    }
    if (cJSON_IsString(p)) {
        return config_set_active_page_by_name(p->valuestring);
    }
    int cnt = config_page_count();
    if (cJSON_IsNumber(d) && cnt > 0) {
        int idx = ((config_active_page() + (int)d->valuedouble) % cnt + cnt) % cnt;
        return config_set_active_page(idx);
    }
    return ESP_ERR_INVALID_ARG;
}

const action_type_t ACTION_TYPE_PAGE = { .type = "page", .validate = validate, .execute = execute };
