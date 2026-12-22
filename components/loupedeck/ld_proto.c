#include <math.h>
#include <stdio.h>
#include <string.h>
#include "ld_proto.h"

/* Upstream connections/serial.js:6-12 (template literal, LF line endings, trailing blank line) */
const char LD_HANDSHAKE_REQ[] =
    "GET /index.html\n"
    "HTTP/1.1\n"
    "Connection: Upgrade\n"
    "Upgrade: websocket\n"
    "Sec-WebSocket-Key: 123abc\n"
    "\n";

size_t ld_ws_prefix(uint8_t out[LD_WS_HDR_MAX], size_t payload_len)
{
    /*
     * Upstream (connections/serial.js:84-103): payload > 0xff -> 14 byte prefix
     * {0x82,0xff,0,0,0,0,len32BE,0,0,0,0}, otherwise {0x82, 0x80+len, 0,0,0,0}.
     * Upstream's 0x80+len overflows a byte for len >= 128 (and collides with the
     * 0xff marker at 127), so we switch to the long form already at len > 125.
     * VERIFY: that the device accepts the long form for 126..255 byte payloads.
     */
    memset(out, 0, LD_WS_HDR_MAX);
    out[0] = LD_WS_MAGIC;
    if (payload_len > 125) {
        out[1] = 0xff;
        out[6] = (uint8_t)(payload_len >> 24);
        out[7] = (uint8_t)(payload_len >> 16);
        out[8] = (uint8_t)(payload_len >> 8);
        out[9] = (uint8_t)(payload_len);
        return 14;
    }
    out[1] = (uint8_t)(0x80 + payload_len);
    return 6;
}

void ld_pkt_header(uint8_t out[LD_PKT_HDR_LEN], uint8_t cmd, uint8_t tid, size_t data_len)
{
    size_t l = LD_PKT_HDR_LEN + data_len;
    out[0] = (uint8_t)(l > 0xff ? 0xff : l);
    out[1] = cmd;
    out[2] = tid;
}

/* REQ-0002: turn 0x82 frames into button / knob / touch events */
bool ld_pkt_parse(const uint8_t *payload, size_t len, ld_pkt_t *out)
{
    if (len < LD_PKT_HDR_LEN) {
        return false;
    }
    size_t msg_len = payload[0]; /* upstream device.js:201 */
    out->cmd = payload[1];
    out->tid = payload[2];
    out->data = payload + LD_PKT_HDR_LEN;
    size_t end = msg_len < len ? msg_len : len; /* slice(3, msgLength) */
    out->data_len = end > LD_PKT_HDR_LEN ? end - LD_PKT_HDR_LEN : 0;
    return true;
}

void ld_rx_reset(ld_rx_t *rx)
{
    rx->len = 0;
}

static void rx_process(ld_rx_t *rx, ld_frame_cb_t cb, void *arg)
{
    for (;;) {
        /* drop everything before the next magic byte */
        size_t i = 0;
        while (i < rx->len && rx->buf[i] != LD_WS_MAGIC) {
            i++;
        }
        if (i) {
            memmove(rx->buf, rx->buf + i, rx->len - i);
            rx->len -= i;
        }
        if (rx->len < 2) {
            return;
        }
        size_t flen = rx->buf[1];
        if (rx->len < 2 + flen) {
            return;
        }
        if (flen > 0 && cb) {
            cb(rx->buf + 2, flen, arg);
        }
        size_t used = 2 + flen;
        memmove(rx->buf, rx->buf + used, rx->len - used);
        rx->len -= used;
    }
}

/* REQ-0002: reassemble frames split across arbitrary chunks */
void ld_rx_feed(ld_rx_t *rx, const uint8_t *data, size_t n, ld_frame_cb_t cb, void *arg)
{
    while (n) {
        size_t room = sizeof(rx->buf) - rx->len;
        size_t c = n < room ? n : room;
        memcpy(rx->buf + rx->len, data, c);
        rx->len += c;
        data += c;
        n -= c;
        rx_process(rx, cb, arg);
        if (c == 0) { /* cannot happen (buffer holds a max frame) but never spin */
            rx->len = 0;
        }
    }
}

bool ld_decode_button(const ld_pkt_t *p, uint8_t *id, bool *pressed)
{
    if (p->data_len < 2) {
        return false;
    }
    *id = p->data[0];
    *pressed = (p->data[1] == 0x00); /* device.js:182 */
    return true;
}

bool ld_decode_knob(const ld_pkt_t *p, uint8_t *id, int8_t *delta)
{
    if (p->data_len < 2) {
        return false;
    }
    *id = p->data[0];
    *delta = (int8_t)p->data[1];
    return true;
}

bool ld_decode_touch(const ld_pkt_t *p, uint16_t *x, uint16_t *y, uint8_t *touch_id)
{
    /* data = [?][x hi][x lo][y hi][y lo][id]; device.js:215-217 */
    if (p->data_len < 6) {
        return false;
    }
    *x = (uint16_t)((p->data[1] << 8) | p->data[2]);
    *y = (uint16_t)((p->data[3] << 8) | p->data[4]);
    *touch_id = p->data[5];
    return true;
}

/* ---------------------------------------------------------------- side screens */

bool ld_side_slot(uint8_t knob_id, uint16_t *x, uint16_t *y)
{
    if (knob_id < LD_KNOB_ID_FIRST || knob_id > LD_KNOB_ID_LAST) {
        return false;
    }
    uint8_t i = (uint8_t)(knob_id - LD_KNOB_ID_FIRST);   /* 0..2 left column, 3..5 right column */
    *x = i < 3 ? 0 : LD_SIDE_RIGHT_X;
    *y = (uint16_t)((i % 3) * LD_SIDE_H);
    return true;
}

int ld_bar_fill(double value, double vmin, double vmax, int len)
{
    if (len <= 0 || !(value == value) || !(vmax > vmin)) {
        return 0;
    }
    if (value <= vmin) {
        return 0;
    }
    if (value >= vmax) {
        return len;
    }
    int n = (int)((value - vmin) / (vmax - vmin) * len + 0.5);
    return n < 0 ? 0 : (n > len ? len : n);
}

size_t ld_format_value(char *out, size_t out_len, double value)
{
    if (!out || out_len == 0) {
        return 0;
    }
    int n;
    /* Round to one decimal first and classify the rounded value: "-0.04" is "0" (no negative zero) and a value that
     * rounds up to 1e9 is "--" like every other magnitude >= 1e9. */
    double r = (value == value && value < 1e9 && value > -1e9) ? round(value * 10.0) / 10.0 : value;
    if (!(r == r) || r >= 1e9 || r <= -1e9) {   /* NaN, +-inf, huge */
        n = snprintf(out, out_len, "--");
    } else if (r == 0) {
        n = snprintf(out, out_len, "0");
    } else if ((double)(long)r == r) {
        n = snprintf(out, out_len, "%ld", (long)r);
    } else {
        n = snprintf(out, out_len, "%.1f", r);
    }
    if (n < 0) {
        out[0] = 0;
        return 0;
    }
    return (size_t)n < out_len ? (size_t)n : out_len - 1;
}

size_t ld_format_value_short(char *out, size_t out_len, double value)
{
    if (!out || out_len == 0) {
        return 0;
    }
    double a = value < 0 ? -value : value;
    if (a == a && a < 999.95) {   /* plain form */
        return ld_format_value(out, out_len, value);
    }
    if (!(a == a) || a >= 999950000000.0) {   /* NaN, +-inf, >= 999.95G */
        return ld_format_value(out, out_len, 1e9);   /* "--" */
    }
    static const char unit[] = { 'k', 'M', 'G' };
    double scale = 1e3;
    int u = 0;
    double r = round(a / scale * 10.0) / 10.0;
    while (r >= 1000.0 && u < 2) {   /* 999.96k rounds to "1000.0k": promote to "1M" */
        scale *= 1e3;
        u++;
        r = round(a / scale * 10.0) / 10.0;
    }
    int n;
    if ((double)(long)r == r) {
        n = snprintf(out, out_len, "%s%ld%c", value < 0 ? "-" : "", (long)r, unit[u]);
    } else {
        n = snprintf(out, out_len, "%s%.1f%c", value < 0 ? "-" : "", r, unit[u]);
    }
    if (n < 0) {
        out[0] = 0;
        return 0;
    }
    return (size_t)n < out_len ? (size_t)n : out_len - 1;
}
