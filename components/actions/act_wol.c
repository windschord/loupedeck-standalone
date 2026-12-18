#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include "lwip/sockets.h"
#include "esp_log.h"
#include "actions.h"

static const char *TAG = "act_wol";

static bool parse_mac(const char *s, uint8_t mac[6])
{
    unsigned v[6];
    char c;
    if (sscanf(s, "%x%c%x%c%x%c%x%c%x%c%x", &v[0], &c, &v[1], &c, &v[2], &c, &v[3], &c, &v[4], &c, &v[5]) != 11) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        if (v[i] > 0xff) {
            return false;
        }
        mac[i] = (uint8_t)v[i];
    }
    return true;
}

static esp_err_t validate(const cJSON *a, char *err, size_t n)
{
    uint8_t mac[6];
    const cJSON *m = cJSON_GetObjectItem(a, "mac");
    const cJSON *b = cJSON_GetObjectItem(a, "broadcast");
    if (!cJSON_IsString(m) || !parse_mac(m->valuestring, mac)) {
        strlcpy(err, "wol: mac like aa:bb:cc:dd:ee:ff required", n);
        return ESP_ERR_INVALID_ARG;
    }
    struct in_addr tmp;
    if (b && (!cJSON_IsString(b) || inet_aton(b->valuestring, &tmp) == 0)) {
        strlcpy(err, "wol: broadcast must be an IPv4 address", n);
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

esp_err_t actions_wol_send(const char *mac_str, const char *broadcast)
{
    uint8_t mac[6];
    if (!mac_str || !parse_mac(mac_str, mac)) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t pkt[102];
    memset(pkt, 0xff, 6);
    for (int i = 0; i < 16; i++) {
        memcpy(pkt + 6 + i * 6, mac, 6);
    }
    struct sockaddr_in dst = { .sin_family = AF_INET, .sin_port = htons(9) };
    if (!inet_aton(broadcast ? broadcast : "255.255.255.255", &dst.sin_addr)) {
        return ESP_ERR_INVALID_ARG;
    }
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) {
        return ESP_FAIL;
    }
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
    int r = sendto(s, pkt, sizeof(pkt), 0, (struct sockaddr *)&dst, sizeof(dst));
    close(s);
    ESP_LOGI(TAG, "magic packet to %s: %s", mac_str, r == (int)sizeof(pkt) ? "sent" : "FAILED");
    return r == (int)sizeof(pkt) ? ESP_OK : ESP_FAIL;
}

static esp_err_t execute(const cJSON *a)
{
    const cJSON *m = cJSON_GetObjectItem(a, "mac");
    const cJSON *b = cJSON_GetObjectItem(a, "broadcast");
    return actions_wol_send(m->valuestring, cJSON_IsString(b) ? b->valuestring : NULL);
}

const action_type_t ACTION_TYPE_WOL = { .type = "wol", .validate = validate, .execute = execute };
