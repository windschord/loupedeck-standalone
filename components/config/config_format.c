#include "config_format.h"
#include <stdio.h>

#define FORMAT "format"
#define SET_ERR(...) do { if (err && err_len) snprintf(err, err_len, __VA_ARGS__); } while (0)

const config_step_t config_steps[CONFIG_FORMAT] = {
    NULL,   /* not used */
};

int config_format_of(const cJSON *root)
{
    const cJSON *v = cJSON_GetObjectItem(root, FORMAT);
    if (!v) {
        return 1;
    }
    const double d = cJSON_IsNumber(v) ? v->valuedouble : 0;
    return d >= 1 && d <= 1e6 && d == (int)d ? (int)d : 0;
}

bool config_set_format(cJSON *root, int n)
{
    while (cJSON_GetObjectItem(root, FORMAT)) {     /* a client can send it twice */
        cJSON_DeleteItemFromObject(root, FORMAT);
    }
    return cJSON_AddNumberToObject(root, FORMAT, n) != NULL;
}

/* REQ-0038 */
esp_err_t config_convert(cJSON *root, int current, const config_step_t *steps, int *from, char *err, size_t err_len)
{
    const int had = config_format_of(root);
    *from = had;
    if (!cJSON_IsObject(root)) {
        SET_ERR("root must be an object");
        return ESP_ERR_INVALID_ARG;
    }
    if (had == 0) {
        SET_ERR(FORMAT " must be a whole number from 1");
        return ESP_ERR_INVALID_ARG;
    }
    if (had > current) {
        SET_ERR("format %d is newer than this firmware (up to %d): update the firmware, then load it again", had, current);   /* REQ-0052; the Web UI looks for the first half */
        return ESP_ERR_NOT_SUPPORTED;
    }
    for (int n = had; n < current; n++) {
        if (steps[n] && !steps[n](root)) {
            SET_ERR("cannot convert format %d to %d", n, n + 1);
            return ESP_FAIL;
        }
    }
    if (!config_set_format(root, current)) {
        SET_ERR("out of memory");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
