/*
 * PC agent link (firmware side): WebSocket client to the PC agent (docs/PC_AGENT_PROTOCOL.md in PR #36), pairing,
 * authenticated commands for the `pc` action, and the RAM-only display overlays pushed by the agent (#35).
 *
 * Threading: one task owns the socket. Other tasks call pclink_send() (serialised) and the UI task reads the overlays
 * through pclink_apply_key() / pclink_apply_side(). The pairing token never leaves this component.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "config.h"
#include "storage.h"
#include "pl_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PCLINK_TOKEN_PATH   STORAGE_DATA_DIR "/pclink.tok"   /* dedicated file, see pl_token.h */
#define PCLINK_DEFAULT_PORT 47800
#define PCLINK_SEND_WAIT_MS 1500        /* how long pclink_send() waits for the agent's response */

typedef enum {
    PCLINK_UNPAIRED = 0,    /* no pairing record */
    PCLINK_WAITING,         /* paired; waiting for the network / wall clock (SNTP) */
    PCLINK_CONNECTING,      /* looking for the agent / handshake */
    PCLINK_CONNECTED,       /* authenticated ping answered */
    PCLINK_AUTH_FAILED,     /* the agent rejected our token: pair again */
    PCLINK_DISABLED,        /* the boot-time crypto self-test or pclink_init() failed: the link is off (fail closed), the record was not read */
} pclink_state_t;

typedef enum { PCLINK_PAIR_IDLE = 0, PCLINK_PAIR_RUNNING, PCLINK_PAIR_OK, PCLINK_PAIR_FAILED } pclink_pair_state_t;

typedef struct {
    pclink_state_t state;
    bool paired;
    uint32_t pairing;               /* names this record for pclink_unpair_only(): another one after every pairing, unpair and restart */
    char agent_id[33];
    char agent_name[33];
    char host[64];                  /* last known address of the agent */
    uint16_t port;
    bool time_synced;
    char error[48];                 /* last connection problem, "" if none */
    pclink_pair_state_t pair_state;
    char pair_error[40];
    char mute[4];                   /* last `state` push for key "mute": "1" / "0" / "" (unknown) */
    uint32_t overlays;              /* active display overrides */
    uint32_t rx_dropped;            /* messages from the agent that failed validation (forged / stale / malformed) */
    esp_err_t unpair_err;           /* what the last pclink_unpair() returned, until a new pairing or a restart (REQ-0055);
                                     * ESP_ERR_INVALID_STATE (with PCLINK_DISABLED): pclink_init() failed, nothing is known */
    bool unreadable;                /* there may be a pairing record on the card that was not read (error, self-test failed): not used */
} pclink_status_t;

typedef struct {
    char id[33];                    /* mDNS TXT `id` ("" if absent) */
    char name[33];                  /* mDNS TXT `name` or the instance name */
    char host[48];                  /* IPv4 literal */
    uint16_t port;
} pclink_agent_t;

/** True once the user has unpaired on this device: a pairing in the internal flash (older firmware) must not be taken over.
 *  Needs only NVS; call before config_init(). */
bool pclink_old_pairing_gone(void);
/** Load the pairing record, create the link task, start SNTP. Call after config_init() (SD card mounted). */
esp_err_t pclink_init(void);
void pclink_get_status(pclink_status_t *out);
bool pclink_connected(void);

/**
 * Pair with an agent (asynchronous; progress in pclink_get_status().pair_state). `code` is the 6-digit code the agent
 * shows. host/port: where the agent listens; host == NULL / "" = find it with mDNS (agent_id selects one when several
 * answer). ESP_ERR_INVALID_STATE when already paired (pclink_unpair() first), ESP_ERR_NOT_FINISHED while a pairing is
 * running, ESP_ERR_NOT_SUPPORTED when the link is disabled (self-test failed), ESP_ERR_INVALID_ARG for malformed arguments.
 */
esp_err_t pclink_pair_start(const char *code, const char *host, uint16_t port, const char *agent_id);
/** Forget the pairing: disconnect, drop overlays, delete the token file. ESP_ERR_NOT_FINISHED: done, but not recorded in NVS, so that the
 *  pairing of an older firmware (pclink_old_pairing_gone()) can come back with a blank card. ESP_FAIL: the file is still there. */
esp_err_t pclink_unpair(void);
/** The same, but only while the record is still the one that pclink_status_t.pairing named; ESP_ERR_INVALID_VERSION: it is not, nothing was
 *  done. */
esp_err_t pclink_unpair_only(uint32_t pairing);
/** mDNS scan for _ldpagent._tcp. Blocks at most min(timeout_ms, 2 s) in total; a scan younger than 5 s is answered from the
 *  cache. Returns the number of agents written to out (names are valid labels or ""). */
size_t pclink_discover(pclink_agent_t *out, size_t max, uint32_t timeout_ms);

/**
 * Send a signed command and wait up to wait_ms for the agent's answer (0 = do not wait). `target` (may be NULL) is matched
 * against the paired agent's name (case-insensitive; "" / "default" / "*" match any).
 * ESP_OK; ESP_ERR_NOT_FOUND (no such target / not paired); ESP_ERR_INVALID_STATE (not connected, clock not set);
 * ESP_ERR_NOT_FINISHED (outgoing rate limit); ESP_ERR_INVALID_SIZE / ESP_ERR_INVALID_ARG (message cannot be built);
 * ESP_ERR_TIMEOUT (no answer); ESP_FAIL (the agent refused: code in the log).
 */
esp_err_t pclink_send(const char *target, const char *cmd, const pl_arg_t *args, size_t nargs, uint32_t wait_ms);

/* ---- display overlays (UI task) ---- */
#define PCLINK_IMG_BYTES_MAX PL_KEY_IMG_BYTES
/**
 * Merge the PC agent's override (or the "OFFLINE" marker of a `pc` key while the agent is unreachable) into the key /
 * side screen about to be rendered. `scratch` (PCLINK_IMG_BYTES_MAX bytes) receives a copy of the overlay image;
 * k->image565 then points to it (valid until the next call with the same scratch).
 */
void pclink_apply_key(int key_index, config_key_t *k, uint16_t *scratch);   /* scratch may be NULL: overlay images are then skipped */
void pclink_apply_side(int knob_id, config_knob_disp_t *d, uint16_t *scratch);

#ifdef __cplusplus
}
#endif
