#include <string.h>
#include "esp_log.h"
#include "actions.h"
#include "pclink.h"

/*
 * {"type":"pc","cmd":"hotkey","keys":["ctrl","shift","m"],"target":"desk"}   (PC_AGENT_PROTOCOL.md section 6)
 *   cmd  hotkey  keys: 1..6 key names
 *        text    text: 1..2048 bytes (UTF-8)
 *        launch  open: an http(s) URL, or an entry of the agent's launch_allowlist (1..1024 bytes)
 *        media   action: play_pause | next | prev | vol_up | vol_down | mute
 *        run     id: [A-Za-z0-9_.-]{1,64}, an entry of the agent's [run.<id>] table (the agent refuses anything else)
 *   target (optional) the paired agent's name; omitted = the paired agent. Only one agent can be paired (v1).
 * The field for `launch` is "open" because "target" already selects the agent.
 */

static const char *TAG = "act_pc";

#define MAX_KEYS 6

static bool str_field(const cJSON *a, const char *name, const char **out)
{
    const cJSON *v = cJSON_GetObjectItem(a, name);
    if (!cJSON_IsString(v)) {
        return false;
    }
    *out = v->valuestring;
    return true;
}

static esp_err_t validate(const cJSON *a, char *err, size_t n)
{
    const char *cmd = NULL, *s = NULL;
    const cJSON *t = cJSON_GetObjectItem(a, "target");
    if (t && (!cJSON_IsString(t) || strlen(t->valuestring) > 32 || !pl_label_valid(t->valuestring, strlen(t->valuestring)))) {
        strlcpy(err, "pc: target must be the agent name (<= 32 bytes)", n);
        return ESP_ERR_INVALID_ARG;
    }
    if (!str_field(a, "cmd", &cmd)) {
        strlcpy(err, "pc: cmd required (hotkey|text|launch|media|run)", n);
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(cmd, "hotkey") == 0) {
        const cJSON *k = cJSON_GetObjectItem(a, "keys");
        const char *names[MAX_KEYS];
        int cnt = cJSON_IsArray(k) ? cJSON_GetArraySize(k) : 0;
        bool ok = cnt >= 1 && cnt <= MAX_KEYS;
        for (int i = 0; ok && i < cnt; i++) {
            const cJSON *e = cJSON_GetArrayItem(k, i);
            ok = cJSON_IsString(e);
            names[i] = ok ? e->valuestring : NULL;
        }
        if (!ok || !pl_valid_hotkey(names, (size_t)cnt)) {
            strlcpy(err, "pc hotkey: keys = 1..6 names like [\"ctrl\",\"shift\",\"m\"]", n);
            return ESP_ERR_INVALID_ARG;
        }
    } else if (strcmp(cmd, "text") == 0) {
        pl_arg_t ta = { .key = "s", .str = s };
        if (!str_field(a, "text", &s) || !pl_valid_text(s) || (ta.str = s, !pl_request_fits("text", &ta, 1))) {
            strlcpy(err, "pc text: text = 1..2048 bytes of UTF-8 (the escaped message must fit 4096 bytes)", n);
            return ESP_ERR_INVALID_ARG;
        }
    } else if (strcmp(cmd, "launch") == 0) {
        pl_arg_t la = { .key = "target", .str = NULL };
        if (!str_field(a, "open", &s) || !pl_valid_launch(s) || (la.str = s, !pl_request_fits("launch", &la, 1))) {
            strlcpy(err, "pc launch: open = URL or allow-listed app (1..1024 bytes, the escaped message must fit 4096 bytes)", n);
            return ESP_ERR_INVALID_ARG;
        }
    } else if (strcmp(cmd, "media") == 0) {
        if (!str_field(a, "action", &s) || !pl_valid_media(s)) {
            strlcpy(err, "pc media: action = play_pause|next|prev|vol_up|vol_down|mute", n);
            return ESP_ERR_INVALID_ARG;
        }
    } else if (strcmp(cmd, "run") == 0) {
        if (!str_field(a, "id", &s) || !pl_valid_run_id(s)) {
            strlcpy(err, "pc run: id = [A-Za-z0-9_.-]{1,64}", n);
            return ESP_ERR_INVALID_ARG;
        }
    } else {
        strlcpy(err, "pc: cmd must be hotkey|text|launch|media|run", n);
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static esp_err_t execute(const cJSON *a)
{
    char err[64];
    if (validate(a, err, sizeof(err)) != ESP_OK) {   /* the action may come from a script / the test endpoint */
        ESP_LOGW(TAG, "%s", err);
        return ESP_ERR_INVALID_ARG;
    }
    const char *cmd = cJSON_GetObjectItem(a, "cmd")->valuestring;
    const cJSON *t = cJSON_GetObjectItem(a, "target");
    const char *target = t ? t->valuestring : NULL;
    pl_arg_t arg = { 0 };
    const char *names[MAX_KEYS];
    if (strcmp(cmd, "hotkey") == 0) {
        const cJSON *k = cJSON_GetObjectItem(a, "keys");
        int cnt = cJSON_GetArraySize(k);
        for (int i = 0; i < cnt; i++) {
            names[i] = cJSON_GetArrayItem(k, i)->valuestring;
        }
        arg.key = "keys";
        arg.list = names;
        arg.nlist = (size_t)cnt;
    } else if (strcmp(cmd, "text") == 0) {
        arg.key = "s";
        arg.str = cJSON_GetObjectItem(a, "text")->valuestring;
    } else if (strcmp(cmd, "launch") == 0) {
        arg.key = "target";
        arg.str = cJSON_GetObjectItem(a, "open")->valuestring;
    } else if (strcmp(cmd, "media") == 0) {
        arg.key = "action";
        arg.str = cJSON_GetObjectItem(a, "action")->valuestring;
    } else {
        arg.key = "id";
        arg.str = cJSON_GetObjectItem(a, "id")->valuestring;
    }
    esp_err_t r = pclink_send(target, cmd, &arg, 1, PCLINK_SEND_WAIT_MS);
    if (r != ESP_OK) {
        ESP_LOGW(TAG, "%s: %s", cmd, esp_err_to_name(r));
    }
    return r;
}

const action_type_t ACTION_TYPE_PC = { .type = "pc", .validate = validate, .execute = execute };
