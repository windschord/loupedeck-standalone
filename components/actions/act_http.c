#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "actions.h"

static const char *TAG = "act_http";

static esp_http_client_method_t parse_method(const char *m)
{
    if (!m || !strcasecmp(m, "GET")) return HTTP_METHOD_GET;
    if (!strcasecmp(m, "POST")) return HTTP_METHOD_POST;
    if (!strcasecmp(m, "PUT")) return HTTP_METHOD_PUT;
    if (!strcasecmp(m, "PATCH")) return HTTP_METHOD_PATCH;
    if (!strcasecmp(m, "DELETE")) return HTTP_METHOD_DELETE;
    if (!strcasecmp(m, "HEAD")) return HTTP_METHOD_HEAD;
    return HTTP_METHOD_MAX;
}

static esp_err_t validate(const cJSON *a, char *err, size_t n)
{
    const cJSON *url = cJSON_GetObjectItem(a, "url");
    const cJSON *m = cJSON_GetObjectItem(a, "method");
    const cJSON *body = cJSON_GetObjectItem(a, "body");
    const cJSON *h = cJSON_GetObjectItem(a, "headers");
    const cJSON *to = cJSON_GetObjectItem(a, "timeout_ms");
    if (to && !cJSON_IsNumber(to)) {
        strlcpy(err, "http: timeout_ms must be a number", n);
        return ESP_ERR_INVALID_ARG;
    }
    if (!cJSON_IsString(url) || (strncmp(url->valuestring, "http://", 7) && strncmp(url->valuestring, "https://", 8))) {
        strlcpy(err, "http: url (http:// or https://) required", n);
        return ESP_ERR_INVALID_ARG;
    }
    if (m && (!cJSON_IsString(m) || parse_method(m->valuestring) == HTTP_METHOD_MAX)) {
        strlcpy(err, "http: bad method", n);
        return ESP_ERR_INVALID_ARG;
    }
    if (body && !cJSON_IsString(body)) {
        strlcpy(err, "http: body must be a string", n);
        return ESP_ERR_INVALID_ARG;
    }
    if (h) {
        const cJSON *it;
        if (!cJSON_IsObject(h)) {
            strlcpy(err, "http: headers must be an object", n);
            return ESP_ERR_INVALID_ARG;
        }
        cJSON_ArrayForEach(it, h) {
            if (!cJSON_IsString(it)) {
                strlcpy(err, "http: header values must be strings", n);
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
    return ESP_OK;
}

static esp_err_t execute(const cJSON *a)
{
    const cJSON *url = cJSON_GetObjectItem(a, "url");
    const cJSON *m = cJSON_GetObjectItem(a, "method");
    const cJSON *body = cJSON_GetObjectItem(a, "body");
    const cJSON *h = cJSON_GetObjectItem(a, "headers");
    const cJSON *to = cJSON_GetObjectItem(a, "timeout_ms");

    esp_http_client_config_t cfg = {
        .url = url->valuestring,
        .method = parse_method(cJSON_IsString(m) ? m->valuestring : NULL),
        /* Upper bound: a stuck target must not hold the action worker (and /api/actions/test) for long. Larger
         * values already stored in config.json are clamped instead of being rejected. */
        .timeout_ms = cJSON_IsNumber(to) && to->valuedouble >= 1 ? (to->valuedouble > ACTIONS_HTTP_TIMEOUT_MAX_MS
                          ? ACTIONS_HTTP_TIMEOUT_MAX_MS : (int)to->valuedouble)
                                                               : ACTIONS_HTTP_TIMEOUT_DEFAULT_MS,
    };
    if (!strncmp(url->valuestring, "https://", 8)) {
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
    }
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return ESP_ERR_NO_MEM;
    }
    const cJSON *it;
    cJSON_ArrayForEach(it, h) {
        esp_http_client_set_header(c, it->string, it->valuestring);
    }
    if (cJSON_IsString(body)) {
        esp_http_client_set_post_field(c, body->valuestring, strlen(body->valuestring));
    }
    esp_err_t err = esp_http_client_perform(c);
    if (err == ESP_OK) {
        int st = esp_http_client_get_status_code(c);
        ESP_LOGI(TAG, "%s -> %d", url->valuestring, st);
        if (st >= 400) {
            err = ESP_FAIL;
        }
    } else {
        ESP_LOGW(TAG, "%s: %s", url->valuestring, esp_err_to_name(err));
    }
    esp_http_client_cleanup(c);
    return err;
}

const action_type_t ACTION_TYPE_HTTP = { .type = "http", .validate = validate, .execute = execute };
