#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "pl_crypto.h"
#include "pl_ws.h"

size_t pl_ws_build_handshake(char *out, size_t cap, const char *host_hdr, const char *path, const uint8_t key_raw[16],
                             char key_b64_out[25])
{
    pl_b64_encode(key_raw, 16, key_b64_out, 25);
    int n = snprintf(out, cap,
                     "GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                     "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
                     path, host_hdr, key_b64_out);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}

void pl_ws_accept_for(const char *key_b64, char accept_out[29])
{
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    uint8_t buf[24 + sizeof(guid)], h[PL_SHA1_LEN];
    size_t kl = strlen(key_b64);
    if (kl > 24) {
        kl = 24;
    }
    memcpy(buf, key_b64, kl);
    memcpy(buf + kl, guid, sizeof(guid) - 1);
    pl_sha1(buf, kl + sizeof(guid) - 1, h);
    pl_b64_encode(h, sizeof(h), accept_out, 29);
}

/* case-insensitive compare of [a, a+n) with lower-case literal b */
static bool ieq(const char *a, size_t n, const char *b)
{
    if (strlen(b) != n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)a[i]) != b[i]) {
            return false;
        }
    }
    return true;
}

/* RFC 9110 5.6.1 list: comma separated tokens, each with optional leading / trailing SP and HTAB */
static bool icontains_token(const char *v, size_t n, const char *tok)
{
    size_t i = 0;
    while (i <= n) {
        size_t s = i;
        while (i < n && v[i] != ',') {
            i++;
        }
        size_t e = i;
        while (s < e && (v[s] == ' ' || v[s] == '\t')) {
            s++;
        }
        while (e > s && (v[e - 1] == ' ' || v[e - 1] == '\t')) {
            e--;
        }
        if (ieq(v + s, e - s, tok)) {
            return true;
        }
        i++;        /* skip the comma */
    }
    return false;
}

pl_ws_hs_t pl_ws_check_handshake(const char *buf, size_t len, const char *key_b64, size_t *consumed)
{
    size_t end = 0;
    bool found = false;
    /* the header including its CRLFCRLF must fit PL_WS_MAX_HDR, however the bytes were chunked on the wire */
    for (size_t i = 0; i + 4 <= len && i + 4 <= PL_WS_MAX_HDR; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            end = i + 4;
            found = true;
            break;
        }
    }
    if (!found) {
        return len >= PL_WS_MAX_HDR ? PL_WS_HS_BAD : PL_WS_HS_NEED_MORE;
    }
    if (end < 12 || memcmp(buf, "HTTP/1.1 101", 12) != 0 || (end > 12 && buf[12] != ' ' && buf[12] != '\r')) {
        return PL_WS_HS_BAD;
    }
    char want[29];
    pl_ws_accept_for(key_b64, want);
    bool up = false, conn = false, acc = false;
    size_t p = 0;
    while (p < end && buf[p] != '\n') {
        p++;    /* skip the status line */
    }
    p++;
    while (p < end) {
        size_t ls = p;
        while (p < end && buf[p] != '\r') {
            p++;
        }
        size_t le = p;
        p += 2;
        if (le == ls) {
            break;
        }
        const char *colon = memchr(buf + ls, ':', le - ls);
        if (!colon) {
            return PL_WS_HS_BAD;
        }
        size_t nl = (size_t)(colon - (buf + ls));
        const char *v = colon + 1;
        size_t vl = le - ls - nl - 1;
        while (vl && (*v == ' ' || *v == '\t')) {
            v++;
            vl--;
        }
        while (vl && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) {
            vl--;
        }
        const char *name = buf + ls;
        if (ieq(name, nl, "upgrade")) {
            up = ieq(v, vl, "websocket");
        } else if (ieq(name, nl, "connection")) {
            conn = conn || icontains_token(v, vl, "upgrade");   /* any Connection line may carry it */
        } else if (ieq(name, nl, "sec-websocket-accept")) {
            acc = vl == 28 && memcmp(v, want, 28) == 0;
        } else if (ieq(name, nl, "sec-websocket-extensions") || ieq(name, nl, "sec-websocket-protocol")) {
            return PL_WS_HS_BAD;    /* we negotiated neither */
        }
    }
    if (!(up && conn && acc)) {
        return PL_WS_HS_BAD;
    }
    if (consumed) {
        *consumed = end;
    }
    return PL_WS_HS_OK;
}

size_t pl_ws_encode(uint8_t *out, size_t cap, uint8_t opcode, const void *payload, size_t n, const uint8_t mask[4])
{
    if (n > PL_WS_MAX_MSG) {
        return 0;
    }
    size_t hl = 2 + (n >= 126 ? 2 : 0) + 4;
    if (cap < hl + n) {
        return 0;
    }
    size_t p = 0;
    out[p++] = (uint8_t)(0x80 | (opcode & 0x0f));
    if (n < 126) {
        out[p++] = (uint8_t)(0x80 | n);
    } else {
        out[p++] = 0x80 | 126;
        out[p++] = (uint8_t)(n >> 8);
        out[p++] = (uint8_t)n;
    }
    memcpy(out + p, mask, 4);
    p += 4;
    const uint8_t *s = payload;
    for (size_t i = 0; i < n; i++) {
        out[p + i] = s[i] ^ mask[i & 3];
    }
    return p + n;
}

enum { S_B0, S_B1, S_EXT, S_PAYLOAD };

void pl_ws_rx_init(pl_ws_rx_t *rx)
{
    memset(rx, 0, sizeof(*rx));
}

static pl_ws_ev_t fail(pl_ws_rx_t *rx, pl_ws_ev_t e)
{
    rx->dead = true;
    rx->dead_ev = e;
    return e;
}

static bool close_payload_ok(const uint8_t *p, size_t n)
{
    if (n == 0) {
        return true;
    }
    if (n == 1) {
        return false;
    }
    unsigned code = (unsigned)p[0] << 8 | p[1];
    bool code_ok = (code >= 1000 && code <= 1003) || (code >= 1007 && code <= 1014) || (code >= 3000 && code <= 4999);
    return code_ok && pl_utf8_valid((const char *)p + 2, n - 2);
}

size_t pl_ws_rx_feed(pl_ws_rx_t *rx, const uint8_t *data, size_t n, pl_ws_ev_t *ev)
{
    size_t i = 0;
    *ev = 0;
    if (rx->dead) {
        *ev = rx->dead_ev;
        return 0;
    }
    while (i < n) {
        uint8_t c = data[i];
        switch (rx->st) {
        case S_B0:
            i++;
            rx->b0 = c;
            rx->fin = c & 0x80;
            rx->opcode = c & 0x0f;
            rx->ctl = rx->opcode & 0x08;
            if (c & 0x70) {
                *ev = fail(rx, PL_WS_EV_PROTO_ERR);
                return i;
            }
            if (rx->ctl) {
                if (!rx->fin || rx->opcode > PL_WS_OP_PONG || rx->opcode < PL_WS_OP_CLOSE) {
                    *ev = fail(rx, PL_WS_EV_PROTO_ERR);
                    return i;
                }
            } else if (rx->opcode == PL_WS_OP_CONT) {
                if (!rx->in_msg) {
                    *ev = fail(rx, PL_WS_EV_PROTO_ERR);
                    return i;
                }
            } else if (rx->opcode == PL_WS_OP_TEXT || rx->opcode == PL_WS_OP_BINARY) {
                if (rx->in_msg) {
                    *ev = fail(rx, PL_WS_EV_PROTO_ERR);
                    return i;
                }
                rx->msg_len = 0;
            } else {
                *ev = fail(rx, PL_WS_EV_PROTO_ERR);    /* reserved data opcode */
                return i;
            }
            rx->st = S_B1;
            break;
        case S_B1: {
            i++;
            if (c & 0x80) {
                *ev = fail(rx, PL_WS_EV_PROTO_ERR);    /* servers must not mask */
                return i;
            }
            uint8_t l = c & 0x7f;
            rx->got = 0;
            if (l < 126) {
                rx->plen = l;
                rx->hdr_left = 0;
            } else {
                if (rx->ctl) {
                    *ev = fail(rx, PL_WS_EV_PROTO_ERR);
                    return i;
                }
                rx->plen_bytes = rx->hdr_left = (l == 126) ? 2 : 8;
                rx->plen = 0;
                rx->st = S_EXT;
                break;
            }
            goto have_len;
        }
        case S_EXT:
            i++;
            rx->plen = rx->plen << 8 | c;
            if (--rx->hdr_left) {
                break;
            }
            if ((rx->plen_bytes == 8 && (rx->plen >> 63)) || (rx->plen_bytes == 2 && rx->plen < 126) ||
                (rx->plen_bytes == 8 && rx->plen < 65536)) {
                *ev = fail(rx, PL_WS_EV_PROTO_ERR);     /* RFC 6455 5.2: the shortest length encoding only */
                return i;
            }
            goto have_len;
        case S_PAYLOAD: {
            size_t take = n - i;
            if (take > rx->plen - rx->got) {
                take = (size_t)(rx->plen - rx->got);
            }
            uint8_t *dst = rx->ctl ? rx->ctl_buf + rx->got : rx->msg + rx->msg_len + rx->got;
            memcpy(dst, data + i, take);
            i += take;
            rx->got += take;
            if (rx->got < rx->plen) {
                break;
            }
            goto frame_done;
        }
        }
        continue;
    have_len:
        if (rx->plen > PL_WS_MAX_MSG || (!rx->ctl && rx->msg_len + rx->plen > PL_WS_MAX_MSG)) {
            *ev = fail(rx, PL_WS_EV_TOO_BIG);
            return i;
        }
        if (rx->ctl && rx->plen > PL_WS_MAX_CTRL) {
            *ev = fail(rx, PL_WS_EV_PROTO_ERR);
            return i;
        }
        rx->st = S_PAYLOAD;
        if (rx->plen == 0) {
            goto frame_done;
        }
        continue;
    frame_done:
        rx->st = S_B0;
        if (rx->ctl) {
            rx->ctl_len = (size_t)rx->plen;
            rx->ctl_buf[rx->ctl_len] = 0;
            if (rx->opcode == PL_WS_OP_CLOSE && !close_payload_ok(rx->ctl_buf, rx->ctl_len)) {
                *ev = fail(rx, PL_WS_EV_PROTO_ERR);     /* RFC 6455 5.5.1 / 7.4: 0 or >= 2 bytes, a code we may receive, UTF-8 reason */
                return i;
            }
            *ev = rx->opcode == PL_WS_OP_PING ? PL_WS_EV_PING : rx->opcode == PL_WS_OP_PONG ? PL_WS_EV_PONG : PL_WS_EV_CLOSE;
            return i;
        }
        if (rx->opcode != PL_WS_OP_CONT) {
            rx->msg_op = rx->opcode;
        }
        rx->msg_len += (size_t)rx->plen;
        if (!rx->fin) {
            rx->in_msg = true;
            continue;
        }
        rx->in_msg = false;
        rx->msg[rx->msg_len] = 0;
        size_t ml = rx->msg_len;
        rx->msg_len = 0;
        if (rx->msg_op == PL_WS_OP_BINARY) {
            *ev = PL_WS_EV_BINARY;
            return i;
        }
        if (!pl_utf8_valid((const char *)rx->msg, ml)) {
            *ev = fail(rx, PL_WS_EV_PROTO_ERR);
            return i;
        }
        rx->msg_len = ml;    /* the caller reads msg_len; it is reset on the next data frame */
        *ev = PL_WS_EV_TEXT;
        return i;
    }
    return i;
}
