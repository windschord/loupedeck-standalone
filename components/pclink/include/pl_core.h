/*
 * Session logic of the PC agent link: turns received text messages into actions (state / ui / ui_clear / responses)
 * and signed requests into text to send. Transport, clock and randomness are injected, so the whole device side of the
 * protocol runs unchanged in the host tests (interop vectors, malformed input, replay, limits) and in the firmware.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pl_proto.h"
#include "pl_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Outgoing rate: the agent allows a burst of 20 and 10 msg/s per connection (§9). We stay below it and keep a reserve
 * for acks / keep-alives, so a fast knob cannot make the agent answer RATE_LIMITED. */
#define PL_TX_BURST        16
#define PL_TX_PER_SEC      8
#define PL_TX_CMD_RESERVE  4        /* commands may not take the last tokens */

typedef struct {
    void *ctx;
    /** Unix time in ms, 0 while the clock is not set (then nothing is signed and nothing is accepted). */
    uint64_t (*now_ms)(void *ctx);
    /** Cryptographically secure random bytes (nonce / cnonce). false = RNG unavailable: nothing is signed or sent (fail closed). */
    bool (*rand)(void *ctx, uint8_t *buf, size_t n);
    /** Send one WebSocket text message. false = the connection is unusable. */
    bool (*send)(void *ctx, const char *text, size_t len);
    /** A verified `state` push (§8). Unknown keys are delivered too; the callee ignores what it does not know. */
    void (*on_state)(void *ctx, const char *key, const char *value);
    void (*on_state_late)(void *ctx, const char *key);     /* a change came too late to be believed: the last value is not the present one */
    /** Apply a complete, verified update. On PL_OK the callee must have taken ownership of u->img. */
    pl_err_t (*on_ui)(void *ctx, pl_update_t *u);
    void (*on_ui_clear)(void *ctx, const pl_target_t *t);
    /** An unsigned response (§7). */
    void (*on_response)(void *ctx, const pl_msg_t *resp);
} pl_core_cfg_t;

typedef struct {
    pl_core_cfg_t cfg;
    uint8_t token[PL_TOKEN_LEN];
    char dev[PL_ID_MAX + 1];
    pl_reasm_t reasm;
    /* §2.3 / §8.1: nonce of our hello / pair_confirm on this connection, and the highest agent counter seen */
    uint8_t cnonce[PL_NONCE_LEN];
    bool have_cnonce;
    uint64_t last_n;
    uint32_t id_ctr;
    /* token bucket for everything we send */
    uint64_t tx_at;
    uint32_t tx_milli;          /* tokens * 1000 */
    uint64_t last_unauth_ack_ms;
    /* statistics (host tests / diagnostics) */
    uint32_t n_dropped, n_applied, n_acks;
    /* scratch (kept off the task stack) */
    uint8_t canon[PL_CANON_MAX];
    uint8_t chunk[PL_CHUNK_MAX + 4];
    char tx[PL_MAX_MSG + 1];
} pl_core_t;

/** token/dev are copied. PL_E_BAD_REQUEST for an invalid dev id. */
pl_err_t pl_core_init(pl_core_t *c, const pl_core_cfg_t *cfg, const uint8_t token[PL_TOKEN_LEN], const char *dev);
/** Wipe the token and drop every transfer. */
void pl_core_deinit(pl_core_t *c);
/** Connection lost / new connection: drop transfers, cnonce and counter (§10.6). Overlays are the callee's business. */
void pl_core_reset(pl_core_t *c);
/** Periodic housekeeping (transfer timeout). */
void pl_core_tick(pl_core_t *c);

/**
 * Process one received text message. Returns PL_OK when it was accepted (or deliberately ignored: unknown event) and the
 * error otherwise; the message has then been dropped (and, for ui / ui_chunk with a known seq, a ui_ack with the error was
 * sent). Never blocks, never keeps pointers into `text`.
 */
pl_err_t pl_core_rx(pl_core_t *c, const char *text, size_t len);

/**
 * Build, sign and send a command. id_out (>= 24 bytes) receives the request id used to match the response.
 * PL_E_NO_CLOCK / PL_E_RATE_LIMITED / PL_E_TOO_LARGE / PL_E_BAD_REQUEST on failure (nothing sent); PL_E_INTERNAL if the
 * transport refused the message.
 */
pl_err_t pl_core_send_cmd(pl_core_t *c, const char *cmd, const pl_arg_t *args, size_t nargs, char id_out[24]);

/* Keep-alive scheduler of a session (pure, so the host tests cover it). The pong deadline is measured from a ping that REALLY
 * went out: when the send is refused (rate limit), pl_ka_sent() is not called, nothing is waited for and the next poll offers
 * the send again. Times are uint32 milliseconds (wrap-around safe). */
typedef enum { PL_KA_IDLE = 0, PL_KA_SEND, PL_KA_TIMEOUT } pl_ka_act_t;
typedef struct {
    bool sent_once;         /* the first message (hello) went out */
    bool waiting;           /* a ping is on the wire and its answer is awaited */
    uint32_t last_at;       /* when the last ping was sent */
} pl_ka_t;
void pl_ka_init(pl_ka_t *k);
/** PL_KA_SEND: a ping is due (the very first one at once, then every `every_ms` after the last send, never while waiting);
 *  PL_KA_TIMEOUT: waiting for more than `timeout_ms` since the send. */
pl_ka_act_t pl_ka_poll(const pl_ka_t *k, uint32_t now, uint32_t every_ms, uint32_t timeout_ms);
/** The ping was sent (call ONLY after a successful send). */
void pl_ka_sent(pl_ka_t *k, uint32_t now);
/** The answer arrived. */
void pl_ka_answered(pl_ka_t *k);

/** Build the unsigned `pair` request (§2.1): code, name and our ephemeral public key. */
pl_err_t pl_build_pair(char *out, size_t cap, size_t *outlen, uint8_t *scratch, size_t scratch_cap, const char *dev,
                       const char *id, uint64_t ts, const uint8_t nonce[PL_NONCE_LEN], const char *code, const char *name,
                       const uint8_t pk[32]);

#ifdef __cplusplus
}
#endif
