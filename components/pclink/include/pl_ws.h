/*
 * Minimal RFC 6455 WebSocket *client* framing for the PC agent link (§1: text frames only, <= 4096 bytes, agent =
 * server). Pure logic (no sockets): handshake build / validate, masked frame encoder, incremental frame decoder with
 * explicit limits. Host-tested incl. byte-wise feeding and malformed frames.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PL_WS_MAX_HDR   1024     /* handshake response headers, bytes */
#define PL_WS_MAX_MSG   4096     /* §1 */
#define PL_WS_MAX_CTRL  125      /* RFC 6455 5.5 */

#define PL_WS_OP_CONT   0x0
#define PL_WS_OP_TEXT   0x1
#define PL_WS_OP_BINARY 0x2
#define PL_WS_OP_CLOSE  0x8
#define PL_WS_OP_PING   0x9
#define PL_WS_OP_PONG   0xa

/** "GET <path> HTTP/1.1" upgrade request. key_raw = 16 random bytes. Returns the length (no NUL counted) or 0 if cap is too small. */
size_t pl_ws_build_handshake(char *out, size_t cap, const char *host_hdr, const char *path, const uint8_t key_raw[16],
                             char key_b64_out[25]);
/** Sec-WebSocket-Accept for a key (28 chars + NUL). */
void pl_ws_accept_for(const char *key_b64, char accept_out[29]);

typedef enum { PL_WS_HS_NEED_MORE = 0, PL_WS_HS_OK, PL_WS_HS_BAD } pl_ws_hs_t;
/**
 * Validate the server's response. NEED_MORE until "\r\n\r\n" arrived; BAD when it is not a 101 with the right
 * Upgrade / Connection / Sec-WebSocket-Accept, carries extensions or a subprotocol we did not ask for, or the headers
 * exceed PL_WS_MAX_HDR. On OK *consumed = bytes of the header (data after it already belongs to the frame stream).
 */
pl_ws_hs_t pl_ws_check_handshake(const char *buf, size_t len, const char *key_b64, size_t *consumed);

/** One masked client frame (FIN set). Returns the length or 0 if cap is too small / payload > PL_WS_MAX_MSG. */
size_t pl_ws_encode(uint8_t *out, size_t cap, uint8_t opcode, const void *payload, size_t n, const uint8_t mask[4]);

typedef enum {
    PL_WS_EV_TEXT = 1,      /* rx->msg / rx->msg_len (NUL-terminated, valid UTF-8) */
    PL_WS_EV_PING,          /* rx->ctl_buf / ctl_len: payload to echo in a pong (rx->msg may hold a TEXT message still being assembled) */
    PL_WS_EV_PONG,
    PL_WS_EV_CLOSE,
    PL_WS_EV_BINARY,        /* not accepted by the protocol: the caller answers BAD_REQUEST / closes */
    PL_WS_EV_PROTO_ERR,     /* masked server frame, reserved bits, bad fragmentation, invalid UTF-8, bad control frame, non-minimal length, invalid CLOSE payload */
    PL_WS_EV_TOO_BIG,       /* a message larger than PL_WS_MAX_MSG */
} pl_ws_ev_t;

typedef struct {
    int st;
    uint8_t b0, plen_bytes, hdr_left;
    uint64_t plen, got;
    bool fin, ctl;
    uint8_t opcode;
    bool in_msg;                    /* inside a fragmented data message */
    uint8_t msg_op;
    uint8_t msg[PL_WS_MAX_MSG + 1]; /* data message being assembled (control payloads go to ctl_buf) */
    size_t msg_len;
    uint8_t ctl_buf[PL_WS_MAX_CTRL + 1];
    size_t ctl_len;
    bool dead;                      /* after PROTO_ERR / TOO_BIG every further feed reports the same error */
    pl_ws_ev_t dead_ev;
} pl_ws_rx_t;

void pl_ws_rx_init(pl_ws_rx_t *rx);
/**
 * Feed received bytes. Returns how many were consumed; stops right after one event (*ev != 0) so the caller can act on it
 * and feed the rest. *ev == 0: all consumed, need more. The control payload of PING/PONG/CLOSE is in rx->ctl_buf/ctl_len.
 */
size_t pl_ws_rx_feed(pl_ws_rx_t *rx, const uint8_t *data, size_t n, pl_ws_ev_t *ev);

#ifdef __cplusplus
}
#endif
