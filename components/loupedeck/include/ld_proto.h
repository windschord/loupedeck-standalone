/*
 * Loupedeck wire protocol helpers (pure C, no ESP-IDF dependency so they can be
 * unit-tested on a host with gcc). See docs/PROTOCOL.md for upstream references.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Commands (upstream constants.js COMMANDS) */
#define LD_CMD_BUTTON_PRESS   0x00
#define LD_CMD_KNOB_ROTATE    0x01
#define LD_CMD_SET_COLOR      0x02
#define LD_CMD_SERIAL         0x03
#define LD_CMD_RESET          0x06
#define LD_CMD_VERSION        0x07
#define LD_CMD_SET_BRIGHTNESS 0x09
#define LD_CMD_MCU            0x0d
#define LD_CMD_DRAW           0x0f
#define LD_CMD_FRAMEBUFF      0x10
#define LD_CMD_SET_VIBRATION  0x1b
#define LD_CMD_TOUCH          0x4d
#define LD_CMD_TOUCH_CT       0x52
#define LD_CMD_TOUCH_END      0x6d
#define LD_CMD_TOUCH_END_CT   0x72

#define LD_WS_MAGIC           0x82
#define LD_WS_HDR_MAX         14   /* max bytes of outgoing frame prefix */
#define LD_PKT_HDR_LEN        3    /* [len][cmd][tid] */
#define LD_RX_MAX_PAYLOAD     255  /* receive length is a single byte (upstream parser.js) */

/* Handshake request sent raw (no 0x82 framing). LF-only line endings, as upstream. */
extern const char LD_HANDSHAKE_REQ[];
#define LD_HANDSHAKE_RESP_PREFIX "HTTP/1.1"

/**
 * Build the outgoing 0x82 frame prefix for a payload of payload_len bytes
 * (payload = inner packet incl. its 3 byte header).
 * @return prefix length (6 or 14)
 */
size_t ld_ws_prefix(uint8_t out[LD_WS_HDR_MAX], size_t payload_len);

/** Build [len][cmd][tid]; len = min(3 + data_len, 0xff) */
void ld_pkt_header(uint8_t out[LD_PKT_HDR_LEN], uint8_t cmd, uint8_t tid, size_t data_len);

typedef struct {
    uint8_t cmd;
    uint8_t tid;
    const uint8_t *data;
    size_t data_len;
} ld_pkt_t;

/** Parse an RX payload (as handed out by ld_rx_feed). Returns false if malformed. */
bool ld_pkt_parse(const uint8_t *payload, size_t len, ld_pkt_t *out);

typedef void (*ld_frame_cb_t)(const uint8_t *payload, size_t len, void *arg);

/** RX reassembly: splits stream on 0x82 <len> <len bytes>. */
typedef struct {
    uint8_t buf[2 + LD_RX_MAX_PAYLOAD];
    size_t len;
} ld_rx_t;

void ld_rx_reset(ld_rx_t *rx);
/** Feed arbitrary-sized chunks; cb is called once per complete frame (never blocks here). */
void ld_rx_feed(ld_rx_t *rx, const uint8_t *data, size_t n, ld_frame_cb_t cb, void *arg);

/* Decoders for ld_pkt_t.data */
bool ld_decode_button(const ld_pkt_t *p, uint8_t *id, bool *pressed);
bool ld_decode_knob(const ld_pkt_t *p, uint8_t *id, int8_t *delta);
bool ld_decode_touch(const ld_pkt_t *p, uint16_t *x, uint16_t *y, uint8_t *touch_id);

#ifdef __cplusplus
}
#endif
