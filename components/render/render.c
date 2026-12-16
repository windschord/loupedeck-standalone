#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "render.h"

static const char *TAG = "render";

esp_err_t render_key(const config_key_t *k, uint16_t *out)
{
    if (!k || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < RENDER_KEY_PIXELS; i++) {
        out[i] = k->present ? k->bg565 : 0;
    }
    if (k->present && k->icon[0] && config_icon_name_valid(k->icon)) {
        char path[96];
        snprintf(path, sizeof(path), CONFIG_ICON_DIR "/%s", k->icon);
        FILE *f = fopen(path, "rb");
        if (f) {
            size_t n = fread(out, 1, CONFIG_ICON_BYTES, f);
            fclose(f);
            if (n != CONFIG_ICON_BYTES) {
                ESP_LOGW(TAG, "icon %s has %u bytes, expected %d", k->icon, (unsigned)n, CONFIG_ICON_BYTES);
            }
        } else {
            ESP_LOGW(TAG, "icon %s not found", k->icon);
        }
    }
    /* TODO(LVGL): overlay k->label here. */
    return ESP_OK;
}
