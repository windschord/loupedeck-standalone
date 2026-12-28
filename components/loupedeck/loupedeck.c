#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "usb/usb_host.h"
#include "usb/cdc_acm_host.h"
#include "loupedeck.h"
#include "ld_proto.h"

static const char *TAG = "loupedeck";

ESP_EVENT_DEFINE_BASE(LD_EVENT);

#define LD_BAUD            256000      /* upstream connections/serial.js:54 */
#define LD_TX_CHUNK        4096
#define LD_MAX_BAND_BYTES  16200       /* one key per FRAMEBUFF; larger rects are banded */
#define LD_ACK_TIMEOUT_MS  500
#define LD_HS_TIMEOUT_MS   1500
#define LD_IO_FAIL_RECONNECT 3         /* consecutive ack timeouts / tx failures before the link is torn down and reopened */
#define LD_MAX_TOUCHES     8
#define LD_SCREEN_W        480
#define LD_SCREEN_H        270

typedef struct {
    uint16_t vid, pid;
    const char *name;
    uint8_t cols, rows;
    uint16_t key_x0;       /* absolute x of key column 0 */
    bool side_strips;      /* left/right 60px strips exist */
} ld_dev_desc_t;

/* upstream device.js:269-297 (Live), 329-352 (Live S), 354-358 (Razer Stream Controller) */
static const ld_dev_desc_t s_devs[] = {
    { 0x2ec2, 0x0004, "Loupedeck Live",         4, 3, 60, true  },
    { 0x2ec2, 0x0006, "Loupedeck Live S",       5, 3, 15, false },
    { 0x1532, 0x0d06, "Razer Stream Controller", 4, 3, 60, true  },
};

typedef enum { ST_IDLE = 0, ST_HANDSHAKE, ST_RUN } ld_state_t;

typedef struct {
    cdc_acm_dev_hdl_t hdl;
    const ld_dev_desc_t *dev;
    volatile ld_state_t state;
    volatile bool connected;
    SemaphoreHandle_t tx_mutex;
    SemaphoreHandle_t hs_sem;
    SemaphoreHandle_t ack_sem;
    SemaphoreHandle_t gone_sem;
    volatile int wait_tid;   /* transaction id the sender is waiting for, -1 when nobody waits (guarded by s_ack_mux) */
    volatile uint8_t ack_tid;/* transaction id the stored response (resp/resp_len) belongs to, 0 = none (s_ack_mux) */
    volatile int io_fails;   /* consecutive failed/unacknowledged commands */
    uint8_t tid;
    ld_rx_t rx;
    ld_info_t info;
    /* touch tracking (only touched from the RX callback) */
    uint8_t touch_ids[LD_MAX_TOUCHES];
    bool touch_used[LD_MAX_TOUCHES];
    /* info query responses (written in RX cb, read after ack) */
    uint8_t resp[64];
    size_t resp_len;
    bool installed;
} ld_ctx_t;

static ld_ctx_t s;
/* Makes "is this the awaited ack? -> store response -> clear wait" atomic w.r.t. the sender's timeout path. */
static portMUX_TYPE s_ack_mux = portMUX_INITIALIZER_UNLOCKED;

/* REQ-0003: close and reconnect automatically on disconnect / error */
/* Ask conn_task to close and reopen the device (same path as a physical unplug). */
static void request_reconnect(const char *why)
{
    if (s.connected || s.state != ST_IDLE) {
        ESP_LOGW(TAG, "reconnecting: %s", why);
        xSemaphoreGive(s.gone_sem);
    }
}

/* ------------------------------------------------------------------ RX path */

static void post_event(ld_event_id_t id, const void *data, size_t size)
{
    /* Zero timeout: never block the USB RX callback. */
    esp_err_t err = esp_event_post(LD_EVENT, id, data, size, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "event %d dropped: %s", id, esp_err_to_name(err));
    }
}

static int8_t key_from_xy(uint16_t x, uint16_t y, uint8_t *screen)
{
    const ld_dev_desc_t *d = s.dev;
    *screen = LD_SCREEN_CENTER;
    if (!d) {
        *screen = LD_SCREEN_NONE;
        return -1;
    }
    uint16_t x1 = d->key_x0 + d->cols * LD_KEY_SIZE;
    if (x < d->key_x0) {
        *screen = d->side_strips ? LD_SCREEN_LEFT : LD_SCREEN_NONE;
        return -1;
    }
    if (x >= x1) {
        *screen = d->side_strips ? LD_SCREEN_RIGHT : LD_SCREEN_NONE;
        return -1;
    }
    uint16_t row = y / LD_KEY_SIZE;
    if (row >= d->rows) {
        return -1;
    }
    return (int8_t)(row * d->cols + (x - d->key_x0) / LD_KEY_SIZE);
}

static void handle_touch(const ld_pkt_t *p, bool end)
{
    uint16_t x, y;
    uint8_t id;
    if (!ld_decode_touch(p, &x, &y, &id)) {
        return;
    }
    int slot = -1, free_slot = -1;
    for (int i = 0; i < LD_MAX_TOUCHES; i++) {
        if (s.touch_used[i] && s.touch_ids[i] == id) {
            slot = i;
        } else if (!s.touch_used[i] && free_slot < 0) {
            free_slot = i;
        }
    }
    ld_touch_evt_t ev = { .touch_id = id, .x = x, .y = y };
    ev.key = key_from_xy(x, y, &ev.screen);
    if (end) {
        ev.phase = LD_TOUCH_END;
        if (slot >= 0) {
            s.touch_used[slot] = false;
        }
    } else if (slot < 0) {
        ev.phase = LD_TOUCH_START; /* first sighting == touchstart (device.js:227) */
        if (free_slot >= 0) {
            s.touch_used[free_slot] = true;
            s.touch_ids[free_slot] = id;
        }
    } else {
        ev.phase = LD_TOUCH_MOVE;
    }
    post_event(LD_EVT_TOUCH, &ev, sizeof(ev));
}

static void on_frame(const uint8_t *payload, size_t len, void *arg)
{
    (void)arg;
    ld_pkt_t p;
    if (!ld_pkt_parse(payload, len, &p)) {
        return;
    }
    switch (p.cmd) {
    case LD_CMD_BUTTON_PRESS: {
        ld_button_evt_t ev = { 0 };
        if (ld_decode_button(&p, &ev.id, &ev.pressed)) {
            post_event(LD_EVT_BUTTON, &ev, sizeof(ev));
        }
        return;
    }
    case LD_CMD_KNOB_ROTATE: {
        ld_knob_evt_t ev;
        if (ld_decode_knob(&p, &ev.id, &ev.delta)) {
            post_event(LD_EVT_KNOB, &ev, sizeof(ev));
        }
        return;
    }
    case LD_CMD_TOUCH:
    case LD_CMD_TOUCH_CT:
        handle_touch(&p, false);
        return;
    case LD_CMD_TOUCH_END:
    case LD_CMD_TOUCH_END_CT:
        handle_touch(&p, true);
        return;
    default:
        break;
    }
    /* Anything else is a response (SERIAL, VERSION, FRAMEBUFF ack, DRAW ack ...) or a tick. */
    bool give = false;
    taskENTER_CRITICAL(&s_ack_mux);
    if (p.tid != 0 && (int)p.tid == s.wait_tid) {
        size_t n = p.data_len < sizeof(s.resp) ? p.data_len : sizeof(s.resp);
        memcpy(s.resp, p.data, n);
        s.resp_len = n;
        s.ack_tid = p.tid;
        s.wait_tid = -1;
        give = true;
    }
    taskEXIT_CRITICAL(&s_ack_mux);
    if (give) {
        xSemaphoreGive(s.ack_sem);
    } /* else: late/unsolicited response for a transaction nobody waits for any more: dropped */
}

static bool usb_data_cb(const uint8_t *data, size_t len, void *arg)
{
    (void)arg;
    if (s.state == ST_HANDSHAKE) {
        /* Upstream treats the first chunk as the handshake reply (serial.js:59-63). */
        if (len >= sizeof(LD_HANDSHAKE_RESP_PREFIX) - 1 &&
            memcmp(data, LD_HANDSHAKE_RESP_PREFIX, sizeof(LD_HANDSHAKE_RESP_PREFIX) - 1) == 0) {
            ld_rx_reset(&s.rx);
            s.state = ST_RUN;
            xSemaphoreGive(s.hs_sem);
        }
        return true;
    }
    if (s.state == ST_RUN) {
        ld_rx_feed(&s.rx, data, len, on_frame, NULL);
    }
    return true;
}

static void usb_event_cb(const cdc_acm_host_dev_event_data_t *event, void *user_ctx)
{
    (void)user_ctx;
    switch (event->type) {
    case CDC_ACM_HOST_ERROR:
        /* A USB transfer error leaves the link in an unknown state (previously it stayed "connected" but dead). */
        ESP_LOGW(TAG, "CDC error %d", event->data.error);
        request_reconnect("CDC_ACM_HOST_ERROR");
        break;
    case CDC_ACM_HOST_DEVICE_DISCONNECTED:
        ESP_LOGW(TAG, "device unplugged");
        xSemaphoreGive(s.gone_sem);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ TX path */

static esp_err_t tx_all(const uint8_t *buf, size_t len)
{
    while (len) {
        size_t c = len > LD_TX_CHUNK ? LD_TX_CHUNK : len;
        esp_err_t err = cdc_acm_host_data_tx_blocking(s.hdl, buf, c, 1000);
        if (err != ESP_OK) {
            return err;
        }
        buf += c;
        len -= c;
    }
    return ESP_OK;
}

/*
 * Send one command. `d1` (small, <= 32 bytes) and `d2` (optional bulk data) are concatenated as the
 * command data. If `wait_ack` the call blocks until the matching transaction response arrives.
 */
static esp_err_t send_cmd(uint8_t cmd, const uint8_t *d1, size_t n1, const uint8_t *d2, size_t n2,
                          bool wait_ack)
{
    uint8_t head[LD_WS_HDR_MAX + LD_PKT_HDR_LEN + 32];
    if (n1 > 32) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (s.tx_mutex == NULL || s.ack_sem == NULL) {
        return ESP_ERR_INVALID_STATE;   /* ld_init() has not run (or failed): e.g. a Web UI script reload during start-up */
    }
    if (!xSemaphoreTake(s.tx_mutex, pdMS_TO_TICKS(3000))) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (s.hdl == NULL || s.state == ST_IDLE) {
        goto out;
    }
    if (++s.tid == 0) {
        s.tid = 1; /* device ignores transaction id 0 (device.js:241) */
    }
    size_t payload_len = LD_PKT_HDR_LEN + n1 + n2;
    size_t pl = ld_ws_prefix(head, payload_len);
    ld_pkt_header(head + pl, cmd, s.tid, n1 + n2);
    pl += LD_PKT_HDR_LEN;
    if (n1) {
        memcpy(head + pl, d1, n1);
        pl += n1;
    }
    if (wait_ack) {
        xSemaphoreTake(s.ack_sem, 0); /* drop a stale give; the strict tid check below is what really protects us */
        taskENTER_CRITICAL(&s_ack_mux);
        s.resp_len = 0;
        s.ack_tid = 0;
        s.wait_tid = s.tid;
        taskEXIT_CRITICAL(&s_ack_mux);
    }
    err = tx_all(head, pl);
    if (err == ESP_OK && n2) {
        err = tx_all(d2, n2);
    }
    if (err != ESP_OK) {
        taskENTER_CRITICAL(&s_ack_mux);
        s.wait_tid = -1;
        taskEXIT_CRITICAL(&s_ack_mux);
        ESP_LOGW(TAG, "tx cmd 0x%02x failed: %s", cmd, esp_err_to_name(err));
        if (++s.io_fails >= LD_IO_FAIL_RECONNECT) {
            s.io_fails = 0;
            request_reconnect("repeated tx failures");
        }
        goto out;
    }
    if (wait_ack) {
        /* Accept only the ack of THIS transaction: an ack that arrives late for an earlier (timed out) command may
         * still have given the semaphore; ignore it and keep waiting for the remaining time. */
        TickType_t t_end = xTaskGetTickCount() + pdMS_TO_TICKS(LD_ACK_TIMEOUT_MS);
        bool acked = false;
        for (;;) {
            TickType_t now = xTaskGetTickCount();
            TickType_t left = (int32_t)(t_end - now) > 0 ? t_end - now : 0;
            if (!xSemaphoreTake(s.ack_sem, left)) {
                break;
            }
            taskENTER_CRITICAL(&s_ack_mux);
            acked = s.ack_tid == s.tid;
            taskEXIT_CRITICAL(&s_ack_mux);
            if (acked) {
                break;
            }
        }
        if (!acked) {
            taskENTER_CRITICAL(&s_ack_mux);
            s.wait_tid = -1;
            s.resp_len = 0;
            taskEXIT_CRITICAL(&s_ack_mux);
            ESP_LOGW(TAG, "no ack for cmd 0x%02x", cmd);
            err = ESP_ERR_TIMEOUT;
            if (++s.io_fails >= LD_IO_FAIL_RECONNECT) {
                s.io_fails = 0;
                request_reconnect("repeated ack timeouts");
            }
            goto out;
        }
    }
    s.io_fails = 0;
out:
    xSemaphoreGive(s.tx_mutex);
    return err;
}

/* ------------------------------------------------------------------ public API */

bool ld_is_connected(void)
{
    return s.connected;
}

esp_err_t ld_get_info(ld_info_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s.connected) {
        return ESP_ERR_INVALID_STATE;
    }
    *out = s.info;
    return ESP_OK;
}

esp_err_t ld_set_brightness(uint8_t level)
{
    uint8_t b = level > 10 ? 10 : level;
    return send_cmd(LD_CMD_SET_BRIGHTNESS, &b, 1, NULL, 0, false);
}

esp_err_t ld_set_button_color(uint8_t button_index, uint8_t r, uint8_t g, uint8_t b)
{
    if (button_index >= LD_NUM_BUTTONS) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t d[4] = { (uint8_t)(LD_ID_BUTTON_FIRST + button_index), r, g, b };
    return send_cmd(LD_CMD_SET_COLOR, d, sizeof(d), NULL, 0, false);
}

esp_err_t ld_vibrate(uint8_t pattern)
{
    return send_cmd(LD_CMD_SET_VIBRATION, &pattern, 1, NULL, 0, false);
}

esp_err_t ld_refresh(void)
{
    /* DRAW with display id "\x00M" (device.js:236, 278) */
    const uint8_t disp[2] = { 0x00, 'M' };
    return send_cmd(LD_CMD_DRAW, disp, sizeof(disp), NULL, 0, false);
}

esp_err_t ld_draw_rect_ex(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px, bool refresh)
{
    if (!px || w == 0 || h == 0 || x + w > LD_SCREEN_W || y + h > LD_SCREEN_H) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t row_bytes = (size_t)w * 2;
    size_t rows_per_band = LD_MAX_BAND_BYTES / row_bytes;
    if (rows_per_band == 0) {
        rows_per_band = 1;
    }
    const uint8_t *src = (const uint8_t *)px; /* ESP32-P4 is little-endian == wire format (RGB565 LE) */
    for (uint16_t row = 0; row < h; row += rows_per_band) {
        uint16_t bh = (uint16_t)((h - row) < rows_per_band ? (h - row) : rows_per_band);
        uint8_t d1[10] = {
            0x00, 'M',
            (uint8_t)(x >> 8), (uint8_t)x,
            (uint8_t)((y + row) >> 8), (uint8_t)(y + row),
            (uint8_t)(w >> 8), (uint8_t)w,
            (uint8_t)(bh >> 8), (uint8_t)bh,
        };
        esp_err_t err = send_cmd(LD_CMD_FRAMEBUFF, d1, sizeof(d1), src + (size_t)row * row_bytes,
                                 (size_t)bh * row_bytes, true /* upstream awaits ack before DRAW */);
        if (err != ESP_OK) {
            return err;
        }
    }
    return refresh ? ld_refresh() : ESP_OK;
}

esp_err_t ld_draw_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px)
{
    return ld_draw_rect_ex(x, y, w, h, px, true);
}

esp_err_t ld_draw_key_ex(uint8_t index, const uint16_t *px, bool refresh)
{
    const ld_dev_desc_t *d = s.dev;
    if (!d || !s.connected) {
        return ESP_ERR_INVALID_STATE;
    }
    if (index >= d->cols * d->rows) {
        return ESP_ERR_INVALID_ARG;
    }
    uint16_t x = d->key_x0 + (index % d->cols) * LD_KEY_SIZE;
    uint16_t y = (index / d->cols) * LD_KEY_SIZE;
    return ld_draw_rect_ex(x, y, LD_KEY_SIZE, LD_KEY_SIZE, px, refresh);
}

esp_err_t ld_draw_key(uint8_t index, const uint16_t *px)
{
    return ld_draw_key_ex(index, px, true);
}

bool ld_has_side_screens(void)
{
    const ld_dev_desc_t *d = s.dev;
    return d && s.connected && d->side_strips;
}

esp_err_t ld_draw_side_ex(uint8_t knob_id, const uint16_t *px, bool refresh)
{
    uint16_t x, y;
    const ld_dev_desc_t *d = s.dev;   /* snapshot: the connection task clears s.dev on disconnect */
    if (!d || !s.connected) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!d->side_strips || !ld_side_slot(knob_id, &x, &y)) {
        return ESP_ERR_INVALID_ARG;
    }
    return ld_draw_rect_ex(x, y, LD_SIDE_W, LD_SIDE_H, px, refresh);
}

esp_err_t ld_draw_key_part(uint8_t index, uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px)
{
    const ld_dev_desc_t *d = s.dev;
    if (!d || !s.connected) {
        return ESP_ERR_INVALID_STATE;
    }
    if (index >= d->cols * d->rows || x + w > LD_KEY_SIZE || y + h > LD_KEY_SIZE) {
        return ESP_ERR_INVALID_ARG;
    }
    return ld_draw_rect_ex((uint16_t)(d->key_x0 + (index % d->cols) * LD_KEY_SIZE + x), (uint16_t)((index / d->cols) * LD_KEY_SIZE + y), w, h, px,
                           false);
}

esp_err_t ld_draw_side_part(uint8_t knob_id, uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px)
{
    uint16_t sx, sy;
    const ld_dev_desc_t *d = s.dev;
    if (!d || !s.connected) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!d->side_strips || !ld_side_slot(knob_id, &sx, &sy) || x + w > LD_SIDE_W || y + h > LD_SIDE_H) {
        return ESP_ERR_INVALID_ARG;
    }
    return ld_draw_rect_ex((uint16_t)(sx + x), (uint16_t)(sy + y), w, h, px, false);
}

esp_err_t ld_draw_side(uint8_t knob_id, const uint16_t *px)
{
    return ld_draw_side_ex(knob_id, px, true);
}

/* ------------------------------------------------------------------ connection management */

static esp_err_t query_info(void)
{
    memset(&s.info, 0, sizeof(s.info));
    strlcpy(s.info.model, s.dev->name, sizeof(s.info.model));
    s.info.key_cols = s.dev->cols;
    s.info.key_rows = s.dev->rows;
    s.info.width = LD_SCREEN_W;
    s.info.height = LD_SCREEN_H;
    if (send_cmd(LD_CMD_SERIAL, NULL, 0, NULL, 0, true) == ESP_OK) {
        size_t n = s.resp_len < sizeof(s.info.serial) - 1 ? s.resp_len : sizeof(s.info.serial) - 1;
        memcpy(s.info.serial, s.resp, n);
        /* trim trailing whitespace like upstream .trim() */
        while (n && (s.info.serial[n - 1] == ' ' || s.info.serial[n - 1] == '\n' || s.info.serial[n - 1] == '\r')) {
            s.info.serial[--n] = 0;
        }
    }
    if (send_cmd(LD_CMD_VERSION, NULL, 0, NULL, 0, true) == ESP_OK && s.resp_len >= 3) {
        snprintf(s.info.version, sizeof(s.info.version), "%u.%u.%u", s.resp[0], s.resp[1], s.resp[2]);
    }
    return ESP_OK;
}

/* REQ-0001: handshake after the CDC-ACM connection */
static esp_err_t do_handshake(void)
{
    xSemaphoreTake(s.hs_sem, 0);
    s.state = ST_HANDSHAKE;
    esp_err_t err = tx_all((const uint8_t *)LD_HANDSHAKE_REQ, strlen(LD_HANDSHAKE_REQ));
    if (err != ESP_OK) {
        s.state = ST_IDLE;
        return err;
    }
    if (!xSemaphoreTake(s.hs_sem, pdMS_TO_TICKS(LD_HS_TIMEOUT_MS))) {
        s.state = ST_IDLE;
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static void conn_task(void *arg)
{
    (void)arg;
    const cdc_acm_host_device_config_t cfg = {
        .connection_timeout_ms = 300,
        .out_buffer_size = LD_TX_CHUNK,
        .in_buffer_size = 512,
        .event_cb = usb_event_cb,
        .data_cb = usb_data_cb,
        .user_arg = NULL,
    };
    for (;;) {
        cdc_acm_dev_hdl_t hdl = NULL;
        const ld_dev_desc_t *dev = NULL;
        for (size_t i = 0; i < sizeof(s_devs) / sizeof(s_devs[0]) && !hdl; i++) {
            /* interface 0: VERIFY which interface index carries the CDC-ACM comm/data pair on the Live */
            if (cdc_acm_host_open(s_devs[i].vid, s_devs[i].pid, 0, &cfg, &hdl) == ESP_OK) {
                dev = &s_devs[i];
            } else {
                hdl = NULL;
            }
        }
        if (!hdl) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        ESP_LOGI(TAG, "opened %s (%04x:%04x)", dev->name, dev->vid, dev->pid);
        xSemaphoreTake(s.gone_sem, 0);
        s.io_fails = 0;
        s.dev = dev;
        s.hdl = hdl;

        const cdc_acm_line_coding_t lc = { .dwDTERate = LD_BAUD, .bCharFormat = 0, .bParityType = 0, .bDataBits = 8 };
        if (cdc_acm_host_line_coding_set(hdl, &lc) != ESP_OK) {
            ESP_LOGW(TAG, "line coding not accepted (VERIFY: device may ignore it)");
        }
        /* VERIFY: whether DTR/RTS must be asserted (node-serialport asserts DTR on open) */
        cdc_acm_host_set_control_line_state(hdl, true, true);

        esp_err_t err = do_handshake();
        if (err == ESP_OK) {
            s.connected = true;
            query_info();
            ESP_LOGI(TAG, "connected: %s serial=%s fw=%s", s.info.model, s.info.serial, s.info.version);
            post_event(LD_EVT_CONNECTED, &s.info, sizeof(s.info));
            xSemaphoreTake(s.gone_sem, portMAX_DELAY);
            s.connected = false;
            post_event(LD_EVT_DISCONNECTED, NULL, 0);
        } else {
            ESP_LOGW(TAG, "handshake failed: %s", esp_err_to_name(err));
            /* wait a moment; if the device is gone gone_sem is set anyway */
            xSemaphoreTake(s.gone_sem, pdMS_TO_TICKS(2000));
        }

        /* Tear down while holding the TX mutex so no sender uses a stale handle. */
        xSemaphoreTake(s.tx_mutex, portMAX_DELAY);
        s.state = ST_IDLE;
        s.hdl = NULL;
        s.dev = NULL;
        xSemaphoreGive(s.tx_mutex);
        cdc_acm_host_close(hdl);
        memset(s.touch_used, 0, sizeof(s.touch_used));
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static void usb_lib_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t flags = 0;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            usb_host_device_free_all();
        }
    }
}

esp_err_t ld_init(void)
{
    if (s.installed) {
        return ESP_ERR_INVALID_STATE;
    }
    s.tx_mutex = xSemaphoreCreateMutex();
    s.hs_sem = xSemaphoreCreateBinary();
    s.ack_sem = xSemaphoreCreateBinary();
    s.gone_sem = xSemaphoreCreateBinary();
    if (!s.tx_mutex || !s.hs_sem || !s.ack_sem || !s.gone_sem) {
        return ESP_ERR_NO_MEM;
    }
    s.wait_tid = -1;

    /*
     * VERIFY (P4): which USB-OTG controller (HS vs FS) the Waveshare board routes to the USB-A host
     * port. VBUS 5V is supplied by the board, not by this code: the owner's unit drives the Loupedeck
     * with a direct USB-A connection (REQ-0021, 2026-12-23, PR #68 build). usb_host_config_t.peripheral_map
     * selects the controller: 0 (default) = High-Speed OTG on P4, BIT1 = Full-Speed OTG. Set it below if the
     * port is wired to FS.
     */
    const usb_host_config_t host_cfg = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
    };
    esp_err_t err = usb_host_install(&host_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "usb_host_install: %s", esp_err_to_name(err));
        return err;
    }
    if (xTaskCreate(usb_lib_task, "usb_lib", 4096, NULL, 10, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    const cdc_acm_host_driver_config_t drv = {
        .driver_task_stack_size = 4096,
        .driver_task_priority = 9,
        .xCoreID = 0,
        .new_dev_cb = NULL,
    };
    err = cdc_acm_host_install(&drv);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "cdc_acm_host_install: %s", esp_err_to_name(err));
        return err;
    }
    if (xTaskCreate(conn_task, "ld_conn", 4096, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s.installed = true;
    return ESP_OK;
}
