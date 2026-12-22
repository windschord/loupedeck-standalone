/*
 * Admission rules of the scripting subsystem, as pure functions (host-tested with every interleaving in
 * test/host_gate.c; script_task.c / script_host_esp.c / script_store.c only supply the real state):
 *
 *  - generation stamps: every queued input event / script action is stamped, when it is ACCEPTED (an input event: when it
 *    is queued; a script action: when the key is pressed, main.c script_action_stamp() + config_dup_*_action(), NOT when
 *    the actions worker gets to it), with the config generation (config_generation(): bumped by every config
 *    replacement) and the VM generation (bumped by every new VM: reload, hard-stop recovery). The script task drops an
 *    item whose stamp no longer matches when it dequeues it, so a successor VM never runs on input that an earlier one
 *    accepted. Input events are checked against the VM generation only; script actions and on_page events against both
 *    (the config generation of an input event only matters for its net.mqtt publishes).
 *  - MQTT: a script publish carries the config generation of the item that issues it and is delivered only if the
 *    broker connection belongs to the same generation (checked under the client lock). A new config's automation can
 *    therefore not reach the old broker, and an old config's item cannot reach the new one. The same rule applies to
 *    the plain "mqtt" action (actions_mqtt_publish_cfg). When the item's config is current but the connection was not
 *    switched yet, the publisher applies the switch itself instead of waiting for the UI task.
 *  - on_page: the page event carries (name, index, generation) captured with the switch itself.
 *  - script store quota: total size / file count / flash space reserved for the configuration.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- generation stamps ---- */
typedef struct {
    uint32_t cfg;   /* config generation at acceptance (0 = unknown: never matches) */
    uint32_t vm;    /* VM generation at acceptance */
} script_stamp_t;

typedef enum {
    SCRIPT_STAMP_FRESH = 0,
    SCRIPT_STAMP_STALE_VM,      /* the VM that accepted it is gone (reload / hard stop): a successor must not see it */
    SCRIPT_STAMP_STALE_CFG,     /* the config was replaced since */
} script_stamp_state_t;

uint32_t script_gen_next(uint32_t g);   /* g + 1, skipping 0 */
/** Script actions and on_page events: both generations must still match. */
script_stamp_state_t script_stamp_check(script_stamp_t s, uint32_t cfg_now, uint32_t vm_now);
/** Input events (on_button / on_knob / on_knob_press / on_touch): only the VM generation counts. A config replacement
 *  does not void them (the user's input is still valid for the script); their config generation matters only for
 *  net.mqtt (the publish verdict below). */
script_stamp_state_t script_stamp_check_input(script_stamp_t s, uint32_t vm_now);

/* ---- MQTT publish verdict after actions_mqtt_publish_gen() refused (ESP_ERR_INVALID_VERSION) ---- */
typedef enum {
    SCRIPT_MQTT_STALE = 0,  /* the item's config was replaced: never publish (not even later) */
    SCRIPT_MQTT_WAIT,       /* the item's config is current but the broker switch is not applied yet: apply it, then retry */
} script_mqtt_verdict_t;
script_mqtt_verdict_t script_mqtt_verdict(uint32_t item_cfg, uint32_t cfg_now);

/* ---- on_page ---- */
/** Whether the script task must call on_page. A page SWITCH always notifies; a config REPLACEMENT (only_if_changed)
 *  only when the page the script was last told about differs (or it was told nothing yet). */
bool script_page_notify_needed(bool only_if_changed, bool told_valid, const char *told_name, int told_idx,
                               const char *name, int idx);

/* ---- script store quota ---- */
#define SCRIPT_STORE_MAX_FILES   16
#define SCRIPT_STORE_MAX_TOTAL   (128 * 1024)   /* all scripts together */
#define SCRIPT_FS_RESERVE        (96 * 1024)    /* flash that scripts must leave free for config.json: tmp + current + .bad, 32KB each (font uploads keep 64KB) */
#define SCRIPT_FS_SLACK          (8 * 1024)     /* block rounding / metadata of the file being written */

typedef enum {
    SCRIPT_QUOTA_OK = 0,
    SCRIPT_QUOTA_FILES,     /* too many script files */
    SCRIPT_QUOTA_TOTAL,     /* total size over the limit */
    SCRIPT_QUOTA_FLASH,     /* would eat into the configuration's reserve (or free space unknown) */
} script_quota_t;
/** others_*: the scripts that stay (every file except the one being written); fs_free_known false: could not ask. */
script_quota_t script_quota_check(size_t others_bytes, int others_count, size_t new_len, bool fs_free_known, uint64_t fs_free);

#ifdef __cplusplus
}
#endif
