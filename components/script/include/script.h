/*
 * Embedded scripting (Berry). One dedicated task owns the VM; everything reaches it through a queue.
 *
 * Threading: script_on_*() are non-blocking (xQueueSend with timeout 0, event dropped when full) and may be
 * called from the esp_event loop task. They never touch the VM. Berry code runs only on the "script" task.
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

#define SCRIPT_DIR        "/data/scripts"
#define SCRIPT_MAIN       "main.be"
#define SCRIPT_MAX_BYTES  (32 * 1024)

/** Create queue + task + supervisor and register the "script" action type. Call after actions_init(), before config_init(). */
esp_err_t script_init(void);
/** False when script_init() failed (or was not called): scripting is unavailable. The script_on_* hooks are then no-ops,
 *  script_start()/script_reload()/script_action_test() return ESP_ERR_INVALID_STATE and the Web UI answers 503. */
bool script_available(void);
/** Load /data/scripts/main.be (asynchronously). Call after config_init() (needs /data). */
esp_err_t script_start(void);
/** Fresh VM + overlay reset + reload main.be; waits (<= timeout_ms) for the result. err gets the script error, if any. */
esp_err_t script_reload(char *err, size_t err_len, uint32_t timeout_ms);

/* Event feed (non-blocking). id: round button 0..7 / knob hardware id 1..6. */
void script_on_button(uint8_t button, bool pressed);
void script_on_knob(uint8_t knob_id, int delta);
void script_on_knob_press(uint8_t knob_id, bool pressed);
void script_on_touch(int key, int phase /* ld_touch_phase_t */);
/** Stamps a configured action (from config_dup_*_action(), before it is submitted) with the VM generation of the moment
 *  the key was pressed ("_vm_gen", only for type "script"), so a script reload while the action waits in the actions
 *  queue drops it instead of running it on the successor VM. Call right after config_dup_*_action(). */
void script_action_stamp(cJSON *act);
/** on_page(name, index) for a page SWITCH or (only_if_changed) a config replacement. name/index/cfg_gen are the snapshot
 *  taken together with the switch (config_page_snapshot_t): if the config was replaced before the script task gets to
 *  it, the event is dropped (the replacement has its own event) instead of reporting a page it did not select. */
void script_on_page(const char *name, int page_index, uint32_t cfg_gen, bool only_if_changed);

/** Safe mode: the previous run crashed (panic/watchdog) or hung while script code was running, so main.be is not
 *  auto-loaded. Persistent (NVS) until cleared by script_safe_mode_clear() or by a user-requested script_reload(). */
bool script_safe_mode(void);
/** Leave safe mode. Fails (and stays in safe mode) if the flag cannot be stored in NVS. */
esp_err_t script_safe_mode_clear(void);

/** POST /api/actions/test for the "script" type: queue the call like a key press would, but wait (<= wait_ms) for the
 *  function to finish. ESP_OK = it returned; ESP_ERR_NOT_FOUND = function not defined; ESP_FAIL = it raised an
 *  error / was stopped (text in err); ESP_ERR_TIMEOUT = still running (it keeps running). */
esp_err_t script_action_test(const cJSON *action, uint32_t wait_ms, char *err, size_t err_len);

/** Recent script output / errors as {"next":N,"safe_mode":bool,"lines":[{"seq":..,"t":ms,"msg":".."}]} with seq > since.
 *  A `since` newer than the newest line (the device restarted since the client last asked) restarts from the oldest line. Caller cJSON_Delete()s. */
cJSON *script_log_json(uint32_t since);

/* script file store: /data/scripts/<name>.be, name = [A-Za-z0-9_-]{1,32}.be */
bool script_name_valid(const char *name);
/* ESP_ERR_INVALID_SIZE: too many files / total size over the script quota; ESP_ERR_NO_MEM: it would eat into the flash
 * the configuration needs (see script_gate.h). Nothing is written in either case. */
esp_err_t script_store_write(const char *name, const char *data, size_t len);
esp_err_t script_store_read(const char *name, char **buf, size_t *len);   /* malloc'd, NUL-terminated */
esp_err_t script_store_delete(const char *name);
cJSON *script_store_list(void);                                            /* [{"name","size"}] */

#ifdef __cplusplus
}
#endif
