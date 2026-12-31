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
#include "storage.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SCRIPT_DIR        STORAGE_DATA_DIR "/scripts"
#define SCRIPT_MAIN       "main.be"
#define SCRIPT_MAX_BYTES  (32 * 1024)

/** Create queue + task + supervisor and register the "script" action type. Call after actions_init(), before config_init(). */
esp_err_t script_init(void);
/** False when script_init() failed (or was not called): scripting is unavailable. The script_on_* hooks are then no-ops,
 *  script_start()/script_reload()/script_action_test() return ESP_ERR_INVALID_STATE and the Web UI answers 503. */
bool script_available(void);
/** Read what scripts have saved with ld.save(). Call after config_init(), before anything can run a script. */
void script_data_load(void);
/** After an attempt to delete all stored data, with storage_lock() held: if script-data.json is gone, forget the values and
 *  refuse ld.save() until the running script is ended (script_stop()) or the scripts are loaded again. */
void script_data_clear(void);
/** Load main.be from SCRIPT_DIR (asynchronously). Call after config_init(). */
esp_err_t script_start(void);
/** Instead of script_start(): main.be is not loaded in this boot. The reason goes to the script log. */
void script_skip_start(const char *why);
/** Fresh VM + overlay reset (not of the saved data) + reload main.be; waits (<= timeout_ms) for the result. err gets the script error, if any. */
esp_err_t script_reload(char *err, size_t err_len, uint32_t timeout_ms);
/** The stored scripts were deleted: end the running script (fresh VM + overlay reset) and load nothing, not even a main.be that was
 *  written meanwhile. Safe mode stays as it is. ESP_OK: nothing runs any more. ESP_ERR_TIMEOUT, ESP_ERR_NO_MEM (too many events are
 *  waiting): the running handler has not returned yet; the script is ended when it does, before the next event. */
esp_err_t script_stop(uint32_t timeout_ms);

/* Event feed (non-blocking). id: round button 0..7 / knob hardware id 1..6. */
void script_on_button(uint8_t button, bool pressed);
void script_on_knob(uint8_t knob_id, int delta);
void script_on_knob_press(uint8_t knob_id, bool pressed);
void script_on_touch(int key, int phase /* ld_touch_phase_t */);
void script_on_page(const char *name, int page_index);   /* name + index from ONE config snapshot (config_active_page_info) */

/** Safe mode: the previous run crashed (panic/watchdog) or hung while script code was running, so main.be is not
 *  auto-loaded. Persistent (NVS) until cleared by script_safe_mode_clear() or by a user-requested script_reload(). */
bool script_safe_mode(void);
/** For a boot that ends without script_init() (no SD card): if the previous run crashed in a script, store the safe mode
 *  now, because the next boot no longer sees how that run ended. */
void script_check_previous_run(void);
/** Leave safe mode. Fails (and stays in safe mode) if the flag cannot be stored in NVS. */
esp_err_t script_safe_mode_clear(void);
/** What to tell the user when that failed with e (REQ-0055). */
const char *script_safe_mode_clear_error(esp_err_t e);

/** POST /api/actions/test for the "script" type: queue the call like a key press would, but wait (<= wait_ms) for the
 *  function to finish. ESP_OK = it returned; ESP_ERR_NOT_FOUND = function not defined; ESP_FAIL = it raised an
 *  error / was stopped (text in err); ESP_ERR_TIMEOUT = still running (it keeps running). */
esp_err_t script_action_test(const cJSON *action, uint32_t wait_ms, char *err, size_t err_len);

/** Recent script output / errors as {"next":N,"safe_mode":bool,"lines":[{"seq":..,"t":ms,"msg":".."}]} with seq > since.
 *  A `since` newer than the newest line (the device restarted since the client last asked) restarts from the oldest line. Caller cJSON_Delete()s. */
cJSON *script_log_json(uint32_t since);

/* script file store: SCRIPT_DIR/<name>.be, name = [A-Za-z0-9_-]{1,32}.be */
bool script_name_valid(const char *name);
/* ESP_ERR_INVALID_STATE: a script exists whose name differs only in upper/lower case (FAT cannot hold both) */
esp_err_t script_store_write(const char *name, const char *data, size_t len);
/** Write a script only if there is none of that name; ESP_ERR_INVALID_STATE: there is one (or it cannot be told). */
esp_err_t script_store_seed(const char *name, const char *data, size_t len);
esp_err_t script_store_read(const char *name, char **buf, size_t *len);   /* malloc'd, NUL-terminated */
esp_err_t script_store_delete(const char *name);
cJSON *script_store_list(void);                                            /* [{"name","size"}] */

#ifdef __cplusplus
}
#endif
