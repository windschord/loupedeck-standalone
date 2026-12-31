/*
 * PC agent link protocol v1, device side: canonical bytes, request signing, parsing and verification of the
 * agent -> device messages (state / ui / ui_chunk / ui_clear / responses). Pure logic: no ESP-IDF, no sockets, no
 * clock; unit tested on the host (components/pclink/test) against vectors produced by pc-agent's ldp-protocol crate.
 *
 * Normative spec: docs/PC_AGENT_PROTOCOL.md in PR #36 (feat/pc-agent). Section numbers (§) below refer to it.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- limits (all explicit; see the PR description) ---- */
#define PL_VERSION            1
#define PL_MAX_MSG            4096        /* §1: one WebSocket text message, bytes */
#define PL_TOKEN_LEN          32
#define PL_NONCE_LEN          16
#define PL_MAC_LEN            32
#define PL_ID_MAX             64          /* §3: dev and id, 1..64 chars */
#define PL_MAX_SKEW_MS        30000       /* §5 */
#define PL_LABEL_MAX          32          /* §10.2: bytes */
#define PL_CHUNK_MAX          2048        /* §10.3: raw bytes per ui_chunk */
#define PL_IMAGE_MAX          32768       /* §10.3 */
#define PL_KEY_COUNT          12          /* §10.1 */
#define PL_KNOB_COUNT         6
#define PL_KEY_IMG_BYTES      (90 * 90 * 2)
#define PL_KNOB_IMG_BYTES     (60 * 90 * 2)
#define PL_TRANSFER_TIMEOUT_MS 5000       /* §10.3 */
#define PL_ARGS_MAX           8
#define PL_CANON_MAX          (PL_MAX_MSG + 512)   /* canonical bytes never exceed the JSON they were derived from by much */
#define PL_STATE_KEY_MAX      32
#define PL_STATE_VALUE_MAX    64

typedef enum {
    PL_OK = 0,
    PL_E_BAD_REQUEST,       /* BAD_REQUEST */
    PL_E_TOO_LARGE,         /* MSG_TOO_LARGE */
    PL_E_UNAUTH,            /* UNAUTHENTICATED */
    PL_E_STALE,             /* STALE_TIMESTAMP */
    PL_E_REPLAY,            /* REPLAY */
    PL_E_UI_BAD_TARGET,
    PL_E_UI_BAD_IMAGE,
    PL_E_UI_TOO_LARGE,
    PL_E_UI_SEQ,
    PL_E_UI_HASH,
    PL_E_INTERNAL,          /* INTERNAL (local failure, e.g. out of memory) */
    PL_E_RATE_LIMITED,      /* RATE_LIMITED */
    PL_E_NO_CLOCK,          /* local: wall clock not set yet (no SNTP); nothing can be signed */
    PL_E_COUNT
} pl_err_t;

/** §9 wire name ("UI_HASH", ...); "INTERNAL" for out-of-range values. */
const char *pl_err_name(pl_err_t e);
/** Reverse of pl_err_name for the codes the agent may send to us; PL_E_INTERNAL for unknown names. */
pl_err_t pl_err_from_name(const char *s);

/* ---- byte writer ---- */
typedef struct {
    uint8_t *p;
    size_t cap, len;
    bool over;
} pl_w_t;
void pl_w_init(pl_w_t *w, uint8_t *p, size_t cap);
void pl_w_u8(pl_w_t *w, uint8_t v);
void pl_w_u32(pl_w_t *w, uint32_t v);
void pl_w_u64(pl_w_t *w, uint64_t v);
void pl_w_bytes(pl_w_t *w, const void *d, size_t n);
void pl_w_lp(pl_w_t *w, const void *d, size_t n);   /* u32be(len) || bytes */
void pl_w_lps(pl_w_t *w, const char *s);

/* ---- device -> agent requests (§3, §4) ---- */
typedef struct {
    const char *key;
    const char *str;                 /* string value, or NULL when `list` is used */
    const char *const *list;         /* array-of-strings value */
    size_t nlist;
} pl_arg_t;

/** §4 canonical bytes of a request. Returns the length, or 0 if it does not fit `cap` / more than PL_ARGS_MAX args. */
size_t pl_canon_request(uint8_t *out, size_t cap, uint32_t v, const char *dev, const char *id, uint64_t ts,
                        const uint8_t nonce[PL_NONCE_LEN], const char *cmd, const pl_arg_t *args, size_t nargs);

/**
 * Serialise (and, when `token` != NULL, sign) a request envelope as JSON text. `scratch` (PL_CANON_MAX bytes) holds the
 * canonical bytes. Fails with PL_E_TOO_LARGE when the JSON would exceed PL_MAX_MSG, PL_E_BAD_REQUEST for invalid
 * UTF-8 / empty or over-long dev, id, cmd or too many args. token == NULL produces the unsigned form used by `pair`.
 */
pl_err_t pl_build_request(char *out, size_t cap, size_t *outlen, uint8_t *scratch, size_t scratch_cap,
                          const uint8_t *token, const char *dev, const char *id, uint64_t ts,
                          const uint8_t nonce[PL_NONCE_LEN], const char *cmd, const pl_arg_t *args, size_t nargs);

/** Append s as a JSON string literal (with quotes) to out at *pos. false on overflow or invalid UTF-8. */
bool pl_json_str(char *out, size_t cap, size_t *pos, const char *s);

/* ---- agent -> device messages (§7, §8, §10) ---- */
typedef enum {
    PL_MSG_RESPONSE = 1,
    PL_MSG_STATE,
    PL_MSG_UI,
    PL_MSG_UI_CHUNK,
    PL_MSG_UI_CLEAR,
    PL_MSG_UNKNOWN_EVENT,   /* a well-formed object with an "event" this version does not know: ignore (§11) */
} pl_msg_kind_t;

typedef struct {
    bool is_knob;
    uint32_t id;            /* agent numbering: key 0..11, knob 0..5 */
} pl_target_t;

typedef struct {
    pl_msg_kind_t kind;
    uint64_t ts;
    uint64_t n;                 /* §8.1 per-connection counter (state / ui / ui_chunk / ui_clear) */
    uint8_t mac[PL_MAC_LEN];
    union {
        struct {
            char id[PL_ID_MAX + 1];
            bool ok;
            char err[33];
            bool has_pk, has_confirm;       /* §2.1 pair answer: agent public key + key confirmation */
            uint8_t pk[32], confirm[32];
            char agent_id[33];
            char agent_name[65];
        } resp;
        struct {
            char key[PL_STATE_KEY_MAX + 1];
            char value[PL_STATE_VALUE_MAX + 1];
        } state;
        struct {
            uint32_t seq;
            pl_target_t target;
            bool has_label;
            char label[PL_LABEL_MAX + 1];
            bool has_fg, has_bg;
            uint8_t fg[3], bg[3];
            bool has_image;
            char format[8];
            uint32_t w, h, size;
            uint8_t sha256[32];
        } ui;
        struct {
            uint32_t seq, offset;
            size_t len;      /* decoded bytes in the caller's chunk buffer */
            bool last;
        } chunk;
        struct {
            pl_target_t target;
        } clear;
    } u;
} pl_msg_t;

/**
 * Parse one text message. Syntax and field-range checks only (no MAC / clock): oversize -> PL_E_TOO_LARGE, anything
 * malformed -> PL_E_BAD_REQUEST. For ui_chunk the decoded data goes to chunk_buf (cap >= PL_CHUNK_MAX); a chunk
 * carrying more than PL_CHUNK_MAX bytes is PL_E_UI_SEQ (§10.3). Unknown top-level fields in the known events are
 * rejected like the reference parser (deny_unknown_fields).
 */
pl_err_t pl_msg_parse(const char *text, size_t len, pl_msg_t *out, uint8_t *chunk_buf, size_t chunk_cap);

/** §8 / §10 MAC verification for a parsed event (constant time), cnonce = nonce of our hello (§8.1). chunk_data = the decoded chunk bytes. */
bool pl_msg_verify(const pl_msg_t *m, const uint8_t token[PL_TOKEN_LEN], const uint8_t cnonce[PL_NONCE_LEN],
                   const uint8_t *chunk_data, uint8_t *scratch, size_t scratch_cap);
/** §10.1: key 0..11, knob 0..5. */
bool pl_target_valid(const pl_target_t *t);
/** |ts - now| <= PL_MAX_SKEW_MS (§5). */
bool pl_ts_ok(uint64_t ts, uint64_t now_ms);

/** §10.2 label rule: <= 32 bytes, valid UTF-8, no control characters (C0, DEL, C1). */
bool pl_label_valid(const char *s, size_t n);
/** The value of a `state` "volume" event (§8): 0..100, or -1 = not known (an empty value, or anything that is not such a number). */
int pl_volume(const char *value);
/** A knob with these two turn actions changes the volume of the PC (REQ-0064). NULL = no action. */
struct cJSON;
bool pl_turns_volume(const struct cJSON *cw, const struct cJSON *ccw);
/** Parse "#rrggbb" (either case). */
bool pl_color_parse(const char *s, uint8_t rgb[3]);

/* ---- command argument validation (device -> agent, §6) ---- */
bool pl_valid_hotkey(const char *const *keys, size_t n);   /* 1..6 names of 1..16 [A-Za-z0-9_] */
bool pl_valid_text(const char *s);                          /* 1..2048 bytes, valid UTF-8, no NUL */
bool pl_valid_launch(const char *s);                        /* 1..1024 bytes, valid UTF-8, no control characters */
bool pl_valid_media(const char *s);                         /* play_pause next prev vol_up vol_down mute */
bool pl_valid_run_id(const char *s);                        /* [A-Za-z0-9_.-]{1,64} */
bool pl_request_fits(const char *cmd, const pl_arg_t *args, size_t nargs);  /* the SIGNED envelope with worst-case dev / id / ts fits PL_MAX_MSG (JSON escaping included) */
bool pl_valid_dev_id(const char *s);                        /* [A-Za-z0-9_.:-]{1,64} (§3), also used for request ids */

/** §2.2 pairing derivation. Everything is derived from the ephemeral secret, the agent's public key, the code and dev id. */
typedef struct {
    uint8_t token[PL_TOKEN_LEN];
    uint8_t confirm_agent[32];
    uint8_t confirm_device[32];
} pl_pairkeys_t;
/** false when the shared secret is all zero (low-order agent key, §2.1 step 4) or the arguments are invalid. */
bool pl_pair_derive(pl_pairkeys_t *k, const uint8_t sk_d[32], const uint8_t pk_d[32], const uint8_t pk_a[32], const char *code,
                    const char *dev);

#ifdef __cplusplus
}
#endif
