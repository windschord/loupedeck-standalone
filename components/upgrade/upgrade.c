#include "upgrade.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "upgrade";
#define NVS_NS     "upgrade"
#define NVS_NEWEST "newest"
#define VERSION_MAX 32      /* of esp_app_desc_t */

/* A whole number of up to 6 digits. */
static bool number(const char **s, int *out)
{
    int n = 0, digits = 0;
    for (; **s >= '0' && **s <= '9'; (*s)++) {
        if (++digits > 6) {
            return false;
        }
        n = n * 10 + (**s - '0');
    }
    *out = n;
    return digits > 0;
}

bool upgrade_parse(const char *version, upgrade_release_t *out)
{
    static const char *const before[] = { "", ".", ".", "-rc." };
    const char *s = *version == 'v' ? version + 1 : version;
    for (int i = 0; i < 4; i++) {
        if (i == 3 && !*s) {
            out->part[3] = INT_MAX;     /* the final release comes after its candidates */
            return true;
        }
        const size_t n = strlen(before[i]);
        if (strncmp(s, before[i], n) != 0) {
            return false;
        }
        s += n;
        if (!number(&s, &out->part[i])) {
            return false;
        }
    }
    return !*s;
}

int upgrade_compare(const upgrade_release_t *a, const upgrade_release_t *b)
{
    for (int i = 0; i < 4; i++) {
        if (a->part[i] != b->part[i]) {
            return a->part[i] < b->part[i] ? -1 : 1;
        }
    }
    return 0;
}

static void remember(const char *version)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_str(h, NVS_NEWEST, version);
        e = e == ESP_OK ? nvs_commit(h) : e;
        nvs_close(h);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "%s could not be remembered as the newest release (%s): tried again at the next boot", version, esp_err_to_name(e));
    }
}

/* REQ-0051 */
bool upgrade_is_downgrade(const char *version, char *newest, size_t newest_len)
{
    upgrade_release_t me, was;
    if (!upgrade_parse(version, &me)) {
        ESP_LOGI(TAG, "%s is not a release: not compared with the releases that ran before", version);
        return false;
    }
    char have[VERSION_MAX] = "";
    size_t len = sizeof(have);
    nvs_handle_t h;
    esp_err_t e = nvs_open(NVS_NS, NVS_READONLY, &h);
    if (e == ESP_OK) {
        e = nvs_get_str(h, NVS_NEWEST, have, &len);
        nvs_close(h);
    }
    if (e == ESP_ERR_NVS_NOT_FOUND) {
        remember(version);
        return false;
    }
    if (e == ESP_ERR_NVS_INVALID_LENGTH) {
        snprintf(have, sizeof(have), "?");      /* longer than any number this firmware knows */
    } else if (e != ESP_OK) {
        /* Nothing is known. Not a reason to refuse to run for ever, and not one to forget a newer release. */
        ESP_LOGE(TAG, "the newest release cannot be read (%s): not compared", esp_err_to_name(e));
        return false;
    }
    /* NVS checks what it reads, so what is not understood here was written by a firmware that numbers its releases differently: a
     * newer one. */
    const int cmp = upgrade_parse(have, &was) ? upgrade_compare(&me, &was) : -1;
    if (cmp > 0) {
        remember(version);
    }
    snprintf(newest, newest_len, "%s", have);
    return cmp < 0;
}
