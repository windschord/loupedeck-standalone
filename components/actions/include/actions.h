/*
 * Action registry. An action is a JSON object {"type": "...", ...}. Each type registers a vtable
 * {validate, execute}. Execution always happens on the action worker task, never on the USB
 * callback / event-loop task.
 *
 * Extension: to add a type (e.g. an embedded script engine) implement an action_type_t in your own
 * component and call actions_register() once at startup. Registering an existing type name replaces it.
 */
#pragma once
#include <stddef.h>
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

/** Create the worker task/queue and register built-in types: http, mqtt, wol, page, script(stub). */
esp_err_t actions_init(void);
esp_err_t actions_register(const action_type_t *t);
esp_err_t actions_validate(const cJSON *action, char *err, size_t err_len);
/** Queue an action for asynchronous execution. Takes ownership of `action` (freed on error too). */
esp_err_t actions_submit(cJSON *action);
/** Execute synchronously in the caller's task (used by the "test" API). */
esp_err_t actions_execute_sync(const cJSON *action);

/** (Re)configure the shared MQTT client; empty/NULL uri disables it. Safe to call repeatedly. */
esp_err_t actions_mqtt_set_uri(const char *uri);

/* built-in type descriptors (registered by actions_init) */
extern const action_type_t ACTION_TYPE_HTTP;
extern const action_type_t ACTION_TYPE_MQTT;
extern const action_type_t ACTION_TYPE_WOL;
extern const action_type_t ACTION_TYPE_PAGE;
extern const action_type_t ACTION_TYPE_SCRIPT;

#ifdef __cplusplus
}
#endif
