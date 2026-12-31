/*
 * Action registry. An action is a JSON object {"type": "...", ...}. Each type registers a vtable
 * {validate, execute}. Execution always happens on the action worker task, never on the USB
 * callback / event-loop task.
 *
 * Extension: to add a type (e.g. an embedded script engine) implement an action_type_t in your own
 * component and call actions_register() once at startup. Registering an existing type name replaces it.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *type;
    /** Check fields; on failure write a short reason to err and return != ESP_OK. May be NULL. */
    esp_err_t (*validate)(const cJSON *action, char *err, size_t err_len);
    /** Perform the action (runs on the worker task and may block). */
    esp_err_t (*execute)(const cJSON *action);
} action_type_t;

/** Create the worker task/queue and register built-in types: http, mqtt, wol, page, pc.
 *  The "script" type is registered by the script component (script_init()); until then it is a stub.
 *  The "service" and "service_dial" types are registered by the services component (services_init()). */
esp_err_t actions_init(void);
esp_err_t actions_register(const action_type_t *t);
esp_err_t actions_validate(const cJSON *action, char *err, size_t err_len);
/** Queue an action for asynchronous execution. Takes ownership of `action` (freed on error too). */
esp_err_t actions_submit(cJSON *action);
/** Execute synchronously in the caller's task. Prefer actions_execute_bounded() from the HTTP server task. */
esp_err_t actions_execute_sync(const cJSON *action);
/**
 * Run a copy of `action` on the worker task and wait at most wait_ms for it (used by POST /api/actions/test so a
 * slow target cannot block the HTTP server). Returns the action's result, ESP_ERR_TIMEOUT if it did not finish in
 * time (it keeps running in the background), ESP_ERR_NO_MEM if the queue is full.
 */
esp_err_t actions_execute_bounded(const cJSON *action, uint32_t wait_ms);
/** Upper bound for the "timeout_ms" field of http actions (longer values are clamped). */
#define ACTIONS_HTTP_TIMEOUT_MAX_MS 10000
#define ACTIONS_HTTP_TIMEOUT_DEFAULT_MS 5000
/** Create the MQTT mutex (called by actions_init(); idempotent). */
esp_err_t actions_mqtt_init(void);

/** (Re)configure the shared MQTT client; empty/NULL uri disables it. Safe to call repeatedly. */
esp_err_t actions_mqtt_set_uri(const char *uri);
/** Subscribe to the topics the knobs of every page show (knobs[].value, REQ-0065). Call it when the config changed. With new topics it
 *  can wait for the network: 10 s for a request, and before that for what the MQTT task is sending or receiving. s_lock keeps
 *  actions_mqtt_publish() waiting as long. */
esp_err_t actions_mqtt_watch_config(void);
/** The latest number that arrived; false = not known (nothing arrived yet, not a number, or no connection to the server). */
bool actions_mqtt_value(const char *topic, const char *field, double *out);
/** `cb` is called when a value changed, came or went (from the MQTT task: must not block). Set it before the client starts. */
void actions_mqtt_on_value(void (*cb)(void));
/** Queue a publish on the shared MQTT client (non-blocking). ESP_ERR_INVALID_STATE if no client. */
esp_err_t actions_mqtt_publish(const char *topic, const char *payload, int qos, bool retain);
/** Send a Wake-on-LAN magic packet (UDP 9). broadcast may be NULL (255.255.255.255). */
esp_err_t actions_wol_send(const char *mac, const char *broadcast);

/* built-in type descriptors (registered by actions_init) */
extern const action_type_t ACTION_TYPE_HTTP;
extern const action_type_t ACTION_TYPE_MQTT;
extern const action_type_t ACTION_TYPE_WOL;
extern const action_type_t ACTION_TYPE_PAGE;
extern const action_type_t ACTION_TYPE_SCRIPT;
extern const action_type_t ACTION_TYPE_PC;   /* needs the pclink component; see act_pc.c */

#ifdef __cplusplus
}
#endif
