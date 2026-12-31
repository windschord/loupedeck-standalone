/*
 * PC agent link, firmware side. All protocol logic is in the pure pl_* files (host tested); this file is the glue to
 * lwIP sockets, mDNS, SNTP, FreeRTOS and the SD card.
 *
 * Roles (PC_AGENT_PROTOCOL.md section 1): the agent is the WebSocket server, we are the client. After the handshake we send an
 * authenticated `ping` (the agent registers a connection with its first authenticated message and then pushes the current
 * state and display rules), keep it alive with a ping every PING_EVERY_MS and reconnect with a capped back-off.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"
#include "auth_crypto.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "mdns.h"
#include "nvs.h"
#include "netif_eth.h"
#include "pl_core.h"
#include "pl_crypto.h"
#include "pl_token.h"
#include "pl_ui.h"
#include "pl_ws.h"
#include "pclink.h"

static const char *TAG = "pclink";

#define SNTP_SERVER        "pool.ntp.org"
#define TIME_VALID_MS      1704067200000ULL      /* 2024-01-01: anything earlier means the clock was never set */
#define CONNECT_TIMEOUT_MS 4000
#define HANDSHAKE_MS       5000
#define PAIR_TIMEOUT_MS    10000
#define PING_EVERY_MS      60000                 /* the agent drops a silent connection after 300 s (section 1) */
#define PING_VOLUME_MS     15000                 /* while the volume is known: the number of a PC that is gone stays for 30 s at most (REQ-0064) */
#define PING_TIMEOUT_MS    15000
#define BACKOFF_MAX_MS     10000                 /* #24: reconnect within 30 s of the agent coming back */
#define AUTH_RETRY_MS      60000
#define TASK_STACK         10240
#define MDNS_SCAN_MS       2000
#define SEND_DEADLINE_MS   5000                  /* upper bound for one send_all() */
#define DISCOVER_MAX_MS    2000                  /* GET /api/pc/discover: total mDNS time (PTR + A lookups) */
#define DISCOVER_MIN_GAP_MS 5000                 /* a new scan only this long after the previous one; in between the cache is served */

/* ------------------------------------------------------------------ state */

static SemaphoreHandle_t s_lock;        /* status, pairing record, overlays */
static SemaphoreHandle_t s_pair_lock;   /* serialises the pairing record on the card: commit of a pairing vs unpair (lock order: s_pair_lock, then storage_lock() or s_lock) */
static SemaphoreHandle_t s_core_lock;   /* the pl_core_t and its scratch buffers */
static SemaphoreHandle_t s_tx_lock;     /* socket writes + s_txf */
static SemaphoreHandle_t s_cmd_lock;    /* one pclink_send() waiting for an answer at a time */
static SemaphoreHandle_t s_resp_sem;    /* signalled by on_response */
static TaskHandle_t s_task;

static pl_core_t *s_core;               /* valid only while a session runs (token inside) */
static pl_ov_t s_ov;
static pl_pairing_t s_pair;
static bool s_paired;
static char s_dev_id[PL_ID_MAX + 1];
static pclink_state_t s_state;
static char s_error[48];
static pclink_pair_state_t s_pair_state;
static char s_pair_error[40];
static char s_mute[4];
static int s_volume = -1;               /* 0..100, -1 = not known */
static uint32_t s_dropped;
static uint32_t s_generation;           /* bumped by unpair / a new pairing: ends the running session */
static volatile int s_fd = -1;
static int s_pair_fd = -1;              /* socket of the running pairing job (protected by s_lock): unpair shuts it down */
static uint32_t s_run_gen;              /* generation the running pairing job started under (link task only) */
static volatile bool s_redraw_pending;
static uint8_t s_txf[PL_WS_MAX_MSG + 16];

static struct {
    bool pending;
    char code[8], host[64], agent_id[33];
    uint16_t port;
} s_job;

static struct {                         /* the answer pclink_send() is waiting for (protected by s_core_lock) */
    bool active;
    bool got;                           /* the answer arrived (stays true across a disconnect right after it) */
    char id[24];
    bool ok;
    char err[33];
} s_wait;
static char s_ping_id[24];              /* protected by s_core_lock */
static volatile bool s_ping_answered;
static volatile bool s_auth_failed;
static bool s_disabled;                 /* the crypto self-test failed: the link stays off (fail closed) */

#define LOCK(l) xSemaphoreTake((l), portMAX_DELAY)
#define UNLOCK(l) xSemaphoreGive((l))

static void set_error(const char *e)
{
    LOCK(s_lock);
    snprintf(s_error, sizeof(s_error), "%s", e ? e : "");
    UNLOCK(s_lock);
}

static void set_state(pclink_state_t st)
{
    LOCK(s_lock);
    bool changed = s_state != st;
    s_state = st;
    UNLOCK(s_lock);
    if (changed) {
        ESP_LOGI(TAG, "state -> %d", (int)st);
        if (config_request_redraw() != ESP_OK) {    /* the offline marker depends on the state */
            s_redraw_pending = true;
        }
    }
}

static void request_redraw(void)
{
    if (config_request_redraw() != ESP_OK) {
        s_redraw_pending = true;
    }
}

static uint64_t wall_ms(void *ctx)
{
    (void)ctx;
    struct timeval tv;
    gettimeofday(&tv, NULL);
    uint64_t ms = (uint64_t)tv.tv_sec * 1000u + (uint64_t)tv.tv_usec / 1000u;
    return ms >= TIME_VALID_MS ? ms : 0;
}

static uint32_t mono_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* Secrets (X25519 secret key, nonces, cnonce) come from the CTR_DRBG of components/auth (auth_random(): seeded once from
 * the hardware entropy source while it is enabled). esp_fill_random() is only documented as true random in that window,
 * which on the radio-less ESP32-P4 is not the case once the app runs. Not seeded = failure (fail closed): no pairing,
 * nothing is signed. WebSocket masks / Sec-WebSocket-Key are not secret and keep using esp_fill_random(). */
static bool rng(uint8_t *buf, size_t n)
{
    return auth_random(buf, n) == 0;
}

static bool rnd(void *ctx, uint8_t *buf, size_t n)
{
    (void)ctx;
    return rng(buf, n);
}

/* ------------------------------------------------------------------ socket helpers */

/* A send must finish within SEND_DEADLINE_MS overall. EAGAIN / EWOULDBLOCK is lwIP's way of reporting that SO_SNDTIMEO
 * expired: give up (the caller drops the connection) instead of retrying forever while holding s_tx_lock / s_core_lock. */
static bool send_all(int fd, const uint8_t *p, size_t n)
{
    uint32_t t0 = mono_ms();
    while (n) {
        int w = send(fd, p, n, 0);
        if (w <= 0) {
            if (w < 0 && errno == EINTR && mono_ms() - t0 < SEND_DEADLINE_MS) {
                continue;
            }
            return false;
        }
        if (n > (size_t)w && mono_ms() - t0 >= SEND_DEADLINE_MS) {
            return false;       /* a peer that accepts a few bytes at a time must not hold the locks either */
        }
        p += w;
        n -= (size_t)w;
    }
    return true;
}

/* one masked client frame; serialised so frames never interleave */
static bool ws_send(int fd, uint8_t opcode, const void *payload, size_t n)
{
    uint8_t mask[4];
    esp_fill_random(mask, sizeof(mask));
    LOCK(s_tx_lock);
    size_t fl = pl_ws_encode(s_txf, sizeof(s_txf), opcode, payload, n, mask);
    bool ok = fl > 0 && send_all(fd, s_txf, fl);
    UNLOCK(s_tx_lock);
    if (!ok && fd >= 0) {
        shutdown(fd, SHUT_RDWR);      /* wake the reader: the connection is unusable */
    }
    return ok;
}

static bool core_send(void *ctx, const char *text, size_t len)
{
    (void)ctx;
    int fd = s_fd;
    return fd >= 0 && ws_send(fd, PL_WS_OP_TEXT, text, len);
}

static int tcp_connect(const char *host, uint16_t port)
{
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM };
    struct addrinfo *res = NULL;
    char ps[8];
    snprintf(ps, sizeof(ps), "%u", (unsigned)port);
    if (getaddrinfo(host, ps, &hints, &res) != 0 || !res) {
        return -1;
    }
    int fd = socket(res->ai_family, res->ai_socktype, 0);
    if (fd < 0) {
        freeaddrinfo(res);
        return -1;
    }
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int r = connect(fd, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);
    if (r != 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    if (r != 0) {
        fd_set w;
        FD_ZERO(&w);
        FD_SET(fd, &w);
        struct timeval tv = { .tv_sec = CONNECT_TIMEOUT_MS / 1000, .tv_usec = (CONNECT_TIMEOUT_MS % 1000) * 1000 };
        int err = 0;
        socklen_t el = sizeof(err);
        if (select(fd + 1, NULL, &w, NULL, &tv) <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0 || err != 0) {
            close(fd);
            return -1;
        }
    }
    fcntl(fd, F_SETFL, fl);
    struct timeval snd = { .tv_sec = 3 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd, sizeof(snd));
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
    return fd;
}

/* buffered reader over the socket that feeds the WebSocket decoder */
typedef struct {
    int fd;
    pl_ws_rx_t *rx;
    uint8_t buf[PL_WS_MAX_HDR + 64];
    size_t pos, len;
} io_t;

#define IO_TIMEOUT (-1)
#define IO_CLOSED  (-2)

/* Wait up to timeout_ms for the next WebSocket event. 0 = *ev set; IO_TIMEOUT; IO_CLOSED. */
static int io_next(io_t *io, uint32_t timeout_ms, pl_ws_ev_t *ev)
{
    uint32_t t0 = mono_ms();
    for (;;) {
        while (io->pos < io->len) {
            size_t used = pl_ws_rx_feed(io->rx, io->buf + io->pos, io->len - io->pos, ev);
            io->pos += used;
            if (*ev) {
                return 0;
            }
        }
        io->pos = io->len = 0;
        uint32_t el = mono_ms() - t0;
        if (el >= timeout_ms) {
            return IO_TIMEOUT;
        }
        uint32_t left = timeout_ms - el;
        fd_set r;
        FD_ZERO(&r);
        FD_SET(io->fd, &r);
        struct timeval tv = { .tv_sec = left / 1000, .tv_usec = (left % 1000) * 1000 };
        int s = select(io->fd + 1, &r, NULL, NULL, &tv);
        if (s < 0 && errno != EINTR) {
            return IO_CLOSED;
        }
        if (s <= 0) {
            continue;
        }
        int n = recv(io->fd, io->buf, sizeof(io->buf), 0);
        if (n <= 0) {
            return IO_CLOSED;
        }
        io->len = (size_t)n;
    }
}

static bool ws_handshake(io_t *io, const char *host, uint16_t port)
{
    uint8_t key[16];
    char kb[25], req[256], hosthdr[96];
    esp_fill_random(key, sizeof(key));
    snprintf(hosthdr, sizeof(hosthdr), "%s:%u", host, (unsigned)port);
    size_t rl = pl_ws_build_handshake(req, sizeof(req), hosthdr, "/", key, kb);
    if (!rl || !send_all(io->fd, (const uint8_t *)req, rl)) {
        return false;
    }
    uint8_t hdr[PL_WS_MAX_HDR + 64];
    size_t got = 0;
    uint32_t t0 = mono_ms();
    while (mono_ms() - t0 < HANDSHAKE_MS) {
        fd_set r;
        FD_ZERO(&r);
        FD_SET(io->fd, &r);
        struct timeval tv = { .tv_sec = 1 };
        if (select(io->fd + 1, &r, NULL, NULL, &tv) <= 0) {
            continue;
        }
        int n = recv(io->fd, hdr + got, sizeof(hdr) - got, 0);
        if (n <= 0) {
            return false;
        }
        got += (size_t)n;
        size_t used = 0;
        pl_ws_hs_t h = pl_ws_check_handshake((const char *)hdr, got, kb, &used);
        if (h == PL_WS_HS_BAD) {
            return false;
        }
        if (h == PL_WS_HS_OK) {
            io->len = got - used;
            memcpy(io->buf, hdr + used, io->len);   /* bytes after the header already belong to the frame stream */
            io->pos = 0;
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------ core callbacks (called with s_core_lock held) */

static void set_volume(int v)
{
    LOCK(s_lock);
    const bool changed = v != s_volume;
    s_volume = v;
    UNLOCK(s_lock);
    if (changed) {
        request_redraw();
    }
}

static void on_state(void *ctx, const char *key, const char *value)
{
    (void)ctx;
    if (strcmp(key, "mute") == 0 && (strcmp(value, "0") == 0 || strcmp(value, "1") == 0)) {
        LOCK(s_lock);
        snprintf(s_mute, sizeof(s_mute), "%s", value);
        UNLOCK(s_lock);
        ESP_LOGI(TAG, "state mute=%s", value);
        request_redraw();   /* an on/off key may show it */
    } else if (strcmp(key, "volume") == 0) {
        set_volume(pl_volume(value));
    }
}

/* The agent tells changes only: after a lost one the number would stay wrong until the next */
static void on_state_late(void *ctx, const char *key)
{
    (void)ctx;
    if (strcmp(key, "volume") == 0) {
        set_volume(-1);
    }
}

static pl_err_t on_ui(void *ctx, pl_update_t *u)
{
    (void)ctx;
    LOCK(s_lock);
    pl_err_t e = pl_ov_apply(&s_ov, u);
    UNLOCK(s_lock);
    if (e == PL_OK) {
        request_redraw();
    }
    return e;
}

static void on_ui_clear(void *ctx, const pl_target_t *t)
{
    (void)ctx;
    LOCK(s_lock);
    bool changed = pl_ov_clear(&s_ov, t);
    UNLOCK(s_lock);
    if (changed) {
        request_redraw();
    }
}

static void on_response(void *ctx, const pl_msg_t *m)
{
    (void)ctx;
    const char *id = m->u.resp.id;
    if (s_ping_id[0] && strcmp(id, s_ping_id) == 0) {
        s_ping_id[0] = 0;
        if (m->u.resp.ok) {
            s_ping_answered = true;
        } else if (strcmp(m->u.resp.err, "UNAUTHENTICATED") == 0) {
            s_auth_failed = true;
        } else if (strcmp(m->u.resp.err, "RATE_LIMITED") != 0) {
            ESP_LOGW(TAG, "ping refused: %s", m->u.resp.err);
            if (strcmp(m->u.resp.err, "STALE_TIMESTAMP") == 0) {
                set_error("agent says our clock is off (check NTP)");
            }
        } else {
            s_ping_answered = true;      /* alive, just busy */
        }
        return;
    }
    if (s_wait.active && strcmp(id, s_wait.id) == 0) {
        s_wait.ok = m->u.resp.ok;
        snprintf(s_wait.err, sizeof(s_wait.err), "%s", m->u.resp.err);
        s_wait.got = true;
        s_wait.active = false;
        xSemaphoreGive(s_resp_sem);
        return;
    }
    if (!m->u.resp.ok) {
        ESP_LOGW(TAG, "agent refused request %s: %s", id, m->u.resp.err);
    }
}

/* ------------------------------------------------------------------ pairing record */

/* The internal flash of a device that ran an older firmware still holds the pairing of that time, and it would be copied again
 * when a blank card is inserted (components/config/flash_migrate.c). Once the user has unpaired, it must not come back. This is
 * written to the flash once in the life of the device. */
#define NVS_NS       "pclink"
#define NVS_OLD_GONE "old_gone"

bool pclink_old_pairing_gone(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_OLD_GONE, &v);
        nvs_close(h);
    }
    return v != 0;
}

static esp_err_t set_old_pairing_gone(void)
{
    nvs_handle_t h;
    if (pclink_old_pairing_gone()) {
        return ESP_OK;
    }
    esp_err_t e = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_u8(h, NVS_OLD_GONE, 1);
        e = e == ESP_OK ? nvs_commit(h) : e;
        nvs_close(h);
    }
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "unpair not recorded: %s", esp_err_to_name(e));
    }
    return e;
}

static void load_pairing(void)
{
    pl_pairing_t p;
    int r = pl_tokfile_load(PCLINK_TOKEN_PATH, &p);
    LOCK(s_lock);
    if (r == 0) {
        s_pair = p;
        s_paired = true;
        s_state = PCLINK_WAITING;
    } else if (r < 0) {
        ESP_LOGW(TAG, "pairing record unreadable: ignored (pair again)");
    }
    UNLOCK(s_lock);
    pl_wipe(&p, sizeof(p));
}

/* ------------------------------------------------------------------ discovery */

/* total_ms bounds the whole scan (PTR query + every A lookup) */
static size_t scan(pclink_agent_t *out, size_t max, uint32_t timeout_ms, uint32_t total_ms)
{
    mdns_result_t *res = NULL;
    size_t n = 0;
    uint32_t t0 = mono_ms();
    if (timeout_ms > total_ms) {
        timeout_ms = total_ms;
    }
    if (mdns_query_ptr("_ldpagent", "_tcp", timeout_ms, (size_t)max * 2, &res) != ESP_OK || !res) {
        return 0;
    }
    for (mdns_result_t *r = res; r && n < max; r = r->next) {
        if (!r->port) {
            continue;
        }
        pclink_agent_t *a = &out[n];
        memset(a, 0, sizeof(*a));
        a->port = r->port;
        if (r->instance_name) {
            pl_name_fit(r->instance_name, a->name);     /* "" if it is not a valid label */
        }
        for (size_t i = 0; i < r->txt_count; i++) {
            const mdns_txt_item_t *t = &r->txt[i];
            if (!t->key || !t->value) {
                continue;
            }
            if (strcmp(t->key, "id") == 0 && pl_agent_id_valid(t->value)) {
                snprintf(a->id, sizeof(a->id), "%s", t->value);
            } else if (strcmp(t->key, "name") == 0 && t->value[0]) {
                char nm[33];
                if (pl_name_fit(t->value, nm) && nm[0]) {
                    snprintf(a->name, sizeof(a->name), "%s", nm);
                }
            }
        }
        bool have = false;
        for (mdns_ip_addr_t *ip = r->addr; ip && !have; ip = ip->next) {
            if (ip->addr.type == ESP_IPADDR_TYPE_V4) {
                esp_ip4_addr_t v4 = ip->addr.u_addr.ip4;
                snprintf(a->host, sizeof(a->host), IPSTR, IP2STR(&v4));
                have = true;
            }
        }
        uint32_t spent = mono_ms() - t0;
        if (!have && r->hostname && spent + 100 < total_ms) {
            esp_ip4_addr_t v4;
            uint32_t left = total_ms - spent;
            if (mdns_query_a(r->hostname, left < 400 ? left : 400, &v4) == ESP_OK) {
                snprintf(a->host, sizeof(a->host), IPSTR, IP2STR(&v4));
                have = true;
            }
        }
        if (have) {
            n++;
        }
    }
    mdns_query_results_free(res);
    return n;
}

/* GET /api/pc/discover runs on the (single) httpd worker: one scan at a time, at most DISCOVER_MAX_MS long, and a new scan
 * only DISCOVER_MIN_GAP_MS after the previous one (in between the cached result is returned without touching the network). */
#define DISC_CACHE_MAX 6
static pclink_agent_t s_disc_cache[DISC_CACHE_MAX];
static size_t s_disc_n;
static uint32_t s_disc_at;
static bool s_disc_valid;
static bool s_disc_busy;

size_t pclink_discover(pclink_agent_t *out, size_t max, uint32_t timeout_ms)
{
    if (!out || !max || !s_lock || !netif_eth_has_ip()) {
        return 0;
    }
    if (max > DISC_CACHE_MAX) {
        max = DISC_CACHE_MAX;
    }
    if (timeout_ms > DISCOVER_MAX_MS) {
        timeout_ms = DISCOVER_MAX_MS;
    }
    LOCK(s_lock);
    bool fresh = s_disc_valid && mono_ms() - s_disc_at < DISCOVER_MIN_GAP_MS;
    bool busy = s_disc_busy;
    if (!fresh && !busy) {
        s_disc_busy = true;
    }
    UNLOCK(s_lock);
    if (fresh || busy) {
        LOCK(s_lock);
        size_t n = s_disc_n < max ? s_disc_n : max;
        memcpy(out, s_disc_cache, n * sizeof(*out));
        UNLOCK(s_lock);
        return n;
    }
    pclink_agent_t tmp[DISC_CACHE_MAX];
    size_t n = scan(tmp, DISC_CACHE_MAX, timeout_ms, timeout_ms);   /* the caller's bound covers the PTR query AND the A lookups */
    LOCK(s_lock);
    memcpy(s_disc_cache, tmp, n * sizeof(tmp[0]));
    s_disc_n = n;
    s_disc_at = mono_ms();
    s_disc_valid = true;
    s_disc_busy = false;
    if (n > max) {
        n = max;
    }
    memcpy(out, s_disc_cache, n * sizeof(*out));
    UNLOCK(s_lock);
    return n;
}

/* ------------------------------------------------------------------ session */

static bool keep_going(uint32_t gen)
{
    LOCK(s_lock);
    bool ok = s_generation == gen && s_paired;
    UNLOCK(s_lock);
    return ok;
}

static void kick(void)
{
    int fd = s_fd;
    if (fd >= 0) {
        shutdown(fd, SHUT_RDWR);
    }
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

static void revert_display(void)
{
    LOCK(s_lock);
    size_t n = pl_ov_clear_all(&s_ov);
    s_mute[0] = 0;
    s_volume = -1;
    UNLOCK(s_lock);
    LOCK(s_core_lock);
    if (s_core) {
        pl_core_reset(s_core);
    }
    UNLOCK(s_core_lock);
    if (n) {
        ESP_LOGI(TAG, "dropped %u display overrides (connection lost)", (unsigned)n);
    }
    request_redraw();
}

typedef enum { PING_SENT, PING_RATE_LIMITED, PING_FAILED } ping_res_t;

/* PING_SENT only when a message really went out (that is what a pong deadline may be measured from). PING_RATE_LIMITED: nothing
 * was sent, the caller retries once the window recovers. */
static ping_res_t send_ping(bool first)
{
    char id[24];
    LOCK(s_core_lock);
    pl_err_t e = s_core ? pl_core_send_cmd(s_core, first ? "hello" : "ping", NULL, 0, id) : PL_E_INTERNAL;
    if (e == PL_OK) {
        snprintf(s_ping_id, sizeof(s_ping_id), "%s", id);
    }
    UNLOCK(s_core_lock);
    return e == PL_OK ? PING_SENT : e == PL_E_RATE_LIMITED ? PING_RATE_LIMITED : PING_FAILED;
}

static void run_session(int fd, const pl_pairing_t *rec, const char *host, uint16_t port, uint32_t gen)
{
    pl_ws_rx_t *rx = calloc(1, sizeof(*rx));
    io_t *io = calloc(1, sizeof(*io));
    pl_core_t *core = calloc(1, sizeof(*core));
    if (!rx || !io || !core) {
        free(rx); free(io); free(core);
        set_error("out of memory");
        return;
    }
    pl_ws_rx_init(rx);
    io->fd = fd;
    io->rx = rx;
    pl_core_cfg_t cfg = { .now_ms = wall_ms, .rand = rnd, .send = core_send, .on_state = on_state, .on_state_late = on_state_late, .on_ui = on_ui,
                          .on_ui_clear = on_ui_clear, .on_response = on_response };
    if (pl_core_init(core, &cfg, rec->token, rec->dev_id) != PL_OK) {
        set_error("bad pairing record");
        free(rx); free(io); free(core);
        return;
    }
    if (!ws_handshake(io, host, port)) {
        set_error("WebSocket handshake failed");
        goto done;
    }
    s_fd = fd;
    s_ping_answered = false;
    s_auth_failed = false;
    s_ping_id[0] = 0;
    LOCK(s_core_lock);
    s_core = core;
    UNLOCK(s_core_lock);
    pl_ka_t ka;
    pl_ka_init(&ka);
    bool connected = false;
    while (keep_going(gen)) {
        LOCK(s_lock);
        const bool volume = s_volume >= 0;
        UNLOCK(s_lock);
        pl_ka_act_t act = pl_ka_poll(&ka, mono_ms(), volume ? PING_VOLUME_MS : PING_EVERY_MS, PING_TIMEOUT_MS);
        if (act == PL_KA_TIMEOUT) {
            set_error("agent not answering");
            break;
        }
        if (act == PL_KA_SEND) {
            ping_res_t pr = send_ping(!ka.sent_once);       /* the first one is the hello */
            if (pr == PING_SENT) {
                pl_ka_sent(&ka, mono_ms());                 /* the pong deadline starts with a real send only */
            } else if (pr == PING_FAILED) {
                set_error("send failed");
                break;
            }                                               /* rate limited: nothing sent, no deadline, retry next round */
        }
        pl_ws_ev_t ev = 0;
        int r = io_next(io, 500, &ev);
        if (r == IO_CLOSED) {
            set_error("connection closed");
            break;
        }
        if (r == 0) {
            if (ev == PL_WS_EV_TEXT) {
                LOCK(s_core_lock);
                pl_err_t e = pl_core_rx(core, (const char *)rx->msg, rx->msg_len);
                UNLOCK(s_core_lock);
                if (e != PL_OK && e != PL_E_NO_CLOCK) {
                    LOCK(s_lock);
                    s_dropped++;
                    UNLOCK(s_lock);
                    ESP_LOGW(TAG, "dropped message from agent: %s", pl_err_name(e));
                }
            } else if (ev == PL_WS_EV_PING) {
                ws_send(fd, PL_WS_OP_PONG, rx->ctl_buf, rx->ctl_len);
            } else if (ev == PL_WS_EV_CLOSE) {
                ws_send(fd, PL_WS_OP_CLOSE, rx->ctl_buf, rx->ctl_len >= 2 ? 2 : 0);
                set_error("agent closed the connection");
                break;
            } else if (ev == PL_WS_EV_BINARY || ev == PL_WS_EV_PROTO_ERR || ev == PL_WS_EV_TOO_BIG) {
                static const uint8_t c1002[2] = { 0x03, 0xea };
                ws_send(fd, PL_WS_OP_CLOSE, c1002, 2);
                set_error("protocol error from agent");
                break;
            }
        }
        LOCK(s_core_lock);
        pl_core_tick(core);
        UNLOCK(s_core_lock);
        if (s_auth_failed) {
            set_error("agent rejected our token: pair again");
            break;
        }
        if (s_ping_answered) {
            s_ping_answered = false;
            pl_ka_answered(&ka);
            if (!connected) {
                connected = true;
                set_error("");
                set_state(PCLINK_CONNECTED);
                ESP_LOGI(TAG, "connected to agent %s", rec->agent_id);
            }
        }
        if (s_redraw_pending) {
            s_redraw_pending = false;
            request_redraw();
        }
    }
done:
    s_fd = -1;
    LOCK(s_core_lock);
    s_core = NULL;
    s_wait.active = false;
    UNLOCK(s_core_lock);
    xSemaphoreGive(s_resp_sem);          /* wake a pclink_send() waiting for an answer that will never come */
    pl_core_deinit(core);
    free(rx);
    free(io);
    free(core);
}

/* resolve where the agent is: mDNS by id first, the stored address as the fallback */
static bool resolve(const pl_pairing_t *rec, char *host, size_t hl, uint16_t *port)
{
    pclink_agent_t found[6];
    size_t n = netif_eth_has_ip() ? scan(found, 6, MDNS_SCAN_MS, MDNS_SCAN_MS + 1500) : 0;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(found[i].id, rec->agent_id) == 0) {
            snprintf(host, hl, "%s", found[i].host);
            *port = found[i].port;
            return true;
        }
    }
    if (rec->host[0]) {
        snprintf(host, hl, "%s", rec->host);
        *port = rec->port ? rec->port : PCLINK_DEFAULT_PORT;
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ pairing job */

static void pair_fail(const char *why)
{
    LOCK(s_lock);
    if (s_generation != s_run_gen) {
        UNLOCK(s_lock);     /* the job was cancelled by unpair / format: its failure is not news, and must not clobber a newer attempt */
        ESP_LOGI(TAG, "stale pairing job ended: %s", why);
        return;
    }
    s_pair_state = PCLINK_PAIR_FAILED;
    snprintf(s_pair_error, sizeof(s_pair_error), "%s", why);
    pl_utf8_trim(s_pair_error);     /* never expose a UTF-8 sequence cut in the middle */
    UNLOCK(s_lock);
    ESP_LOGW(TAG, "pairing failed: %s", why);
}


static void do_pair(void)
{
    uint8_t sk_d[32] = { 0 }, pk_d[32] = { 0 };
    pl_pairkeys_t keys;
    char agent_name[33] = "pc";    /* agent name between the two pairing steps */
    int stage = 1;                  /* 1: waiting for the pair answer, 2: waiting for the pair_confirm answer */
    memset(&keys, 0, sizeof(keys));
    char code[8], host[64], want_id[33];
    uint16_t port;
    LOCK(s_lock);
    if (!s_job.pending) {       /* cancelled by unpair between the link task's look and now */
        UNLOCK(s_lock);
        return;
    }
    s_run_gen = s_generation;
    snprintf(code, sizeof(code), "%s", s_job.code);
    snprintf(host, sizeof(host), "%s", s_job.host);
    snprintf(want_id, sizeof(want_id), "%s", s_job.agent_id);
    bool port_given = s_job.port != 0;
    port = port_given ? s_job.port : PCLINK_DEFAULT_PORT;
    s_job.pending = false;
    UNLOCK(s_lock);

    if (!host[0]) {
        pclink_agent_t found[6];
        size_t n = netif_eth_has_ip() ? scan(found, 6, MDNS_SCAN_MS, MDNS_SCAN_MS + 1500) : 0;
        size_t pick = n;
        for (size_t i = 0; i < n; i++) {
            if (want_id[0] ? strcmp(found[i].id, want_id) == 0 : true) {
                if (pick != n) {
                    pair_fail("several agents found: select one");
                    return;
                }
                pick = i;
            }
        }
        if (pick == n) {
            pair_fail("no agent found (mDNS); give its address");
            return;
        }
        snprintf(host, sizeof(host), "%s", found[pick].host);
        if (!port_given) {
            port = found[pick].port;        /* mDNS decides the port only when the caller gave none */
        }
        snprintf(want_id, sizeof(want_id), "%s", found[pick].id);
    }
    int fd = tcp_connect(host, port);
    if (fd < 0) {
        pair_fail("cannot connect to the agent");
        return;
    }
    LOCK(s_lock);
    bool stale = s_generation != s_run_gen;     /* unpair / format ran while we were connecting */
    if (!stale) {
        s_pair_fd = fd;                         /* check and registration are one step: from here unpair can cut the socket */
    }
    UNLOCK(s_lock);
    if (stale) {
        close(fd);                              /* never registered, nothing was sent */
        ESP_LOGI(TAG, "stale pairing job ended before the handshake");
        return;
    }
    pl_ws_rx_t *rx = calloc(1, sizeof(*rx));
    io_t *io = calloc(1, sizeof(*io));
    uint8_t *scratch = malloc(PL_CANON_MAX);
    char *msg = malloc(PL_MAX_MSG + 1);
    if (!rx || !io || !scratch || !msg) {
        pair_fail("out of memory");
        goto out;
    }
    pl_ws_rx_init(rx);
    io->fd = fd;
    io->rx = rx;
    if (!ws_handshake(io, host, port)) {
        pair_fail("WebSocket handshake failed");
        goto out;
    }
    uint64_t now = wall_ms(NULL);
    if (!now) {
        pair_fail("clock not set (NTP)");
        goto out;
    }
    uint8_t nonce[PL_NONCE_LEN];
    /* §2.1: a throw-away X25519 key pair per attempt; sk_d never leaves this function and is wiped after the derivation */
    if (!rng(nonce, sizeof(nonce)) || !rng(sk_d, sizeof(sk_d))) {
        pair_fail("random number generator not available");
        goto out;
    }
    if (!pl_x25519_pub(pk_d, sk_d)) {
        pair_fail("key generation failed");     /* never send an all-zero public key */
        goto out;
    }
    size_t ml = 0;
    if (pl_build_pair(msg, PL_MAX_MSG + 1, &ml, scratch, PL_CANON_MAX, s_dev_id, "pair-1", now, nonce, code, "Loupedeck", pk_d) != PL_OK ||
        !ws_send(fd, PL_WS_OP_TEXT, msg, ml)) {
        pair_fail("cannot send the pairing request");
        goto out;
    }
    uint32_t t0 = mono_ms();
    for (;;) {
        uint32_t el = mono_ms() - t0;
        pl_ws_ev_t ev = 0;
        if (el >= PAIR_TIMEOUT_MS || io_next(io, PAIR_TIMEOUT_MS - el, &ev) != 0) {
            pair_fail("no answer (wrong code? the agent drops the connection)");
            goto out;
        }
        if (ev == PL_WS_EV_PING) {
            ws_send(fd, PL_WS_OP_PONG, rx->ctl_buf, rx->ctl_len);
            continue;
        }
        if (ev != PL_WS_EV_TEXT) {
            pair_fail("unexpected frame from the agent");
            goto out;
        }
        pl_msg_t *m = calloc(1, sizeof(*m));
        uint8_t chunk[8];
        if (!m) {
            pair_fail("out of memory");
            goto out;
        }
        pl_err_t pe = pl_msg_parse((const char *)rx->msg, rx->msg_len, m, chunk, sizeof(chunk));
        bool is_resp = pe == PL_OK && m->kind == PL_MSG_RESPONSE && strcmp(m->u.resp.id, stage == 1 ? "pair-1" : "pair-2") == 0;
        if (!is_resp) {
            free(m);
            continue;       /* an event pushed before the answer, or noise: wait for the response */
        }
        if (!m->u.resp.ok) {
            char why[40];
            snprintf(why, sizeof(why), "agent refused: %.24s", m->u.resp.err);
            free(m);
            pair_fail(why);
            goto out;
        }
        if (stage == 1) {
            /* §2.1 step 4: derive, check the agent's key confirmation in constant time, then forget sk_d */
            bool good = m->u.resp.has_pk && m->u.resp.has_confirm &&
                        pl_pair_derive(&keys, sk_d, pk_d, m->u.resp.pk, code, s_dev_id) &&
                        pl_ct_eq(keys.confirm_agent, m->u.resp.confirm, 32);
            pl_wipe(sk_d, sizeof(sk_d));
            /* Validate everything that ends up in the stored record BEFORE pair_confirm: once the confirmation is sent the
             * agent persists the pairing, so a record we cannot store would leave a one-sided pairing. */
            if (pl_agent_id_valid(m->u.resp.agent_id)) {
                snprintf(want_id, sizeof(want_id), "%s", m->u.resp.agent_id);
            }
            pl_agent_name_sanitize(m->u.resp.agent_name, agent_name);
            pl_wipe(m, sizeof(*m));
            free(m);
            if (!good) {
                pl_wipe(&keys, sizeof(keys));
                pair_fail("wrong code, or the agent's answer was not valid");
                goto out;
            }
            if (!pl_agent_id_valid(want_id)) {
                pl_wipe(&keys, sizeof(keys));
                pair_fail("the agent sent no valid id");
                goto out;
            }
            /* step 5: signed pair_confirm on the same connection (it doubles as hello). Not for a cancelled job: the agent would
             * persist a pairing the device has already forgotten. */
            LOCK(s_lock);
            bool cancelled = s_generation != s_run_gen;
            UNLOCK(s_lock);
            if (cancelled) {
                pl_wipe(&keys, sizeof(keys));
                pair_fail("pairing cancelled");     /* dropped as stale */
                goto out;
            }
            char cfb[48];
            pl_b64_encode(keys.confirm_device, 32, cfb, sizeof(cfb));
            pl_arg_t carg = { .key = "confirm", .str = cfb };
            uint64_t n2 = wall_ms(NULL);
            if (!n2 || !rng(nonce, sizeof(nonce)) || pl_build_request(msg, PL_MAX_MSG + 1, &ml, scratch, PL_CANON_MAX, keys.token, s_dev_id, "pair-2", n2, nonce,
                                        "pair_confirm", &carg, 1) != PL_OK ||
                !ws_send(fd, PL_WS_OP_TEXT, msg, ml)) {
                pl_wipe(&keys, sizeof(keys));
                pair_fail("cannot send the pairing confirmation");
                goto out;
            }
            stage = 2;
            t0 = mono_ms();
            continue;
        }
        bool ok2 = m->u.resp.ok;
        pl_wipe(m, sizeof(*m));
        free(m);
        pl_pairing_t rec;
        memset(&rec, 0, sizeof(rec));
        snprintf(rec.dev_id, sizeof(rec.dev_id), "%s", s_dev_id);
        snprintf(rec.agent_id, sizeof(rec.agent_id), "%s", want_id);
        snprintf(rec.agent_name, sizeof(rec.agent_name), "%s", agent_name);
        snprintf(rec.host, sizeof(rec.host), "%s", host);
        rec.port = port;
        memcpy(rec.token, keys.token, PL_TOKEN_LEN);
        pl_wipe(&keys, sizeof(keys));
        if (!ok2 || !pl_pairing_valid(&rec)) {
            pl_wipe(&rec, sizeof(rec));
            pair_fail("the agent did not accept the confirmation");
            goto out;
        }
        /* Commit: token file + RAM state as ONE step against unpair (s_pair_lock). A job that was cancelled meanwhile (unpair,
         * storage format) sees another generation and stores nothing, so an unpair that already answered 200 stays true. */
        LOCK(s_pair_lock);
        LOCK(s_lock);
        bool fresh = s_generation == s_run_gen && !s_paired;
        UNLOCK(s_lock);
        if (!fresh) {
            UNLOCK(s_pair_lock);
            pl_wipe(&rec, sizeof(rec));
            pair_fail("pairing cancelled");
            goto out;
        }
        if (pl_tokfile_save(PCLINK_TOKEN_PATH, &rec) != 0) {
            UNLOCK(s_pair_lock);
            pl_wipe(&rec, sizeof(rec));
            pair_fail("cannot store the pairing (SD card)");
            goto out;
        }
        LOCK(s_lock);
        s_pair = rec;
        s_paired = true;
        s_generation++;
        s_pair_state = PCLINK_PAIR_OK;
        s_pair_error[0] = 0;
        s_state = PCLINK_WAITING;
        UNLOCK(s_lock);
        UNLOCK(s_pair_lock);
        ESP_LOGI(TAG, "paired with agent %s", rec.agent_id);
        pl_wipe(&rec, sizeof(rec));
        break;
    }
out:
    pl_wipe(sk_d, sizeof(sk_d));
    pl_wipe(&keys, sizeof(keys));
    pl_wipe(code, sizeof(code));
    ws_send(fd, PL_WS_OP_CLOSE, "\x03\xe8", 2);
    LOCK(s_lock);
    s_pair_fd = -1;             /* before close(): unpair must never shut down a recycled descriptor */
    UNLOCK(s_lock);
    close(fd);
    free(rx);
    free(io);
    free(scratch);
    free(msg);
}

/* ------------------------------------------------------------------ task */

static void wait_ms(uint32_t ms)
{
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ms));
}

static bool time_ok(void)
{
    return wall_ms(NULL) != 0;
}

static void start_sntp(void)
{
    static bool started;
    if (started || !netif_eth_has_ip()) {
        return;
    }
    esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG(SNTP_SERVER);
    esp_err_t e = esp_netif_sntp_init(&sc);
    started = e == ESP_OK;
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "sntp: %s (no wall clock: the agent link stays down)", esp_err_to_name(e));
    }
}

static void link_task(void *arg)
{
    (void)arg;
    uint32_t fails = 0;
    for (;;) {
        start_sntp();
        if (s_redraw_pending) {         /* a redraw request that failed while no session ran (full queue) must not wait for the next session */
            s_redraw_pending = false;
            request_redraw();
        }
        LOCK(s_lock);
        bool job = s_job.pending;
        bool paired = s_paired;
        pl_pairing_t rec = s_pair;
        uint32_t gen = s_generation;
        UNLOCK(s_lock);
        if (job) {
            do_pair();
            continue;
        }
        if (!paired) {
            set_state(PCLINK_UNPAIRED);
            wait_ms(1000);
            continue;
        }
        if (!netif_eth_has_ip() || !time_ok()) {
            set_state(PCLINK_WAITING);
            wait_ms(1000);
            continue;
        }
        set_state(PCLINK_CONNECTING);
        char host[64];
        uint16_t port = 0;
        int fd = -1;
        if (resolve(&rec, host, sizeof(host), &port)) {
            fd = tcp_connect(host, port);
        }
        if (fd >= 0 && keep_going(gen)) {
            fails = 0;
            run_session(fd, &rec, host, port, gen);
            close(fd);
            revert_display();                       /* section 10.6: everything back to config.json */
            if (s_auth_failed) {
                set_state(PCLINK_AUTH_FAILED);
                wait_ms(AUTH_RETRY_MS);
                s_auth_failed = false;
                pl_wipe(&rec, sizeof(rec));
                continue;
            }
        } else {
            if (fd >= 0) {
                close(fd);
            }
            if (!s_error[0] || fd < 0) {
                set_error("agent not reachable");
            }
        }
        pl_wipe(&rec, sizeof(rec));
        set_state(PCLINK_CONNECTING);
        uint32_t d = 1000u << (fails < 4 ? fails : 4);
        fails++;
        wait_ms(d > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : d);
    }
}

/* ------------------------------------------------------------------ public API */

static void free_sync(void)
{
    SemaphoreHandle_t *all[] = { &s_pair_lock, &s_core_lock, &s_tx_lock, &s_cmd_lock, &s_resp_sem };
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        if (*all[i]) {
            vSemaphoreDelete(*all[i]);
            *all[i] = NULL;
        }
    }
}

esp_err_t pclink_init(void)
{
    if (s_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    s_pair_lock = xSemaphoreCreateMutex();
    s_core_lock = xSemaphoreCreateMutex();
    s_tx_lock = xSemaphoreCreateMutex();
    s_cmd_lock = xSemaphoreCreateMutex();
    s_resp_sem = xSemaphoreCreateBinary();
    SemaphoreHandle_t lock = xSemaphoreCreateMutex();
    if (!lock || !s_pair_lock || !s_core_lock || !s_tx_lock || !s_cmd_lock || !s_resp_sem) {
        free_sync();        /* no half-initialised state: every entry point sees s_lock == NULL and refuses */
        if (lock) {
            vSemaphoreDelete(lock);
        }
        return ESP_ERR_NO_MEM;
    }
    s_lock = lock;          /* published last: s_lock != NULL means every object exists */
    pl_ov_init(&s_ov);
    if (!pl_crypto_selftest()) {
        s_disabled = true;
        s_state = PCLINK_DISABLED;
        snprintf(s_error, sizeof(s_error), "crypto self-test failed");
        ESP_LOGE(TAG, "crypto self-test FAILED (X25519 / HKDF / HMAC known-answer): the PC agent link is disabled");
        return ESP_ERR_INVALID_RESPONSE;
    }
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_ETH);
    snprintf(s_dev_id, sizeof(s_dev_id), "ld-%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    load_pairing();
    if (xTaskCreate(link_task, "pclink", TASK_STACK, NULL, 5, &s_task) != pdPASS) {
        /* no task, no link: drop the objects and the loaded record so status / unpair / pair all see "not initialised" */
        SemaphoreHandle_t l = s_lock;
        s_lock = NULL;
        s_task = NULL;
        pl_wipe(&s_pair, sizeof(s_pair));
        s_paired = false;
        s_state = PCLINK_UNPAIRED;
        free_sync();
        vSemaphoreDelete(l);
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "device id %s, %s", s_dev_id, s_paired ? "paired" : "not paired");
    return ESP_OK;
}

void pclink_get_status(pclink_status_t *o)
{
    memset(o, 0, sizeof(*o));
    if (!s_lock) {
        return;
    }
    LOCK(s_lock);
    o->state = s_state;
    o->paired = s_paired;
    if (s_paired) {
        snprintf(o->agent_id, sizeof(o->agent_id), "%s", s_pair.agent_id);
        snprintf(o->agent_name, sizeof(o->agent_name), "%s", s_pair.agent_name);
        snprintf(o->host, sizeof(o->host), "%s", s_pair.host);
        o->port = s_pair.port;
    }
    snprintf(o->error, sizeof(o->error), "%s", s_error);
    o->pair_state = s_pair_state;
    snprintf(o->pair_error, sizeof(o->pair_error), "%s", s_pair_error);
    snprintf(o->mute, sizeof(o->mute), "%s", s_mute);
    o->rx_dropped = s_dropped;
    for (uint32_t i = 0; i < PL_KEY_COUNT; i++) {
        o->overlays += s_ov.key[i].active;
    }
    for (uint32_t i = 0; i < PL_KNOB_COUNT; i++) {
        o->overlays += s_ov.knob[i].active;
    }
    UNLOCK(s_lock);
    o->time_synced = time_ok();
}

bool pclink_connected(void)
{
    return s_lock && s_state == PCLINK_CONNECTED;
}

esp_err_t pclink_pair_start(const char *code, const char *host, uint16_t port, const char *agent_id)
{
    if (!s_lock || !s_task) {
        return ESP_ERR_NOT_SUPPORTED;       /* not initialised, or its task could not be created: nobody would run the job (503) */
    }
    if (!code || strlen(code) != 6 || (host && !pl_host_valid(host)) || (agent_id && agent_id[0] && !pl_agent_id_valid(agent_id))) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < 6; i++) {
        if (!isdigit((unsigned char)code[i])) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    LOCK(s_lock);
    if (s_disabled) {
        UNLOCK(s_lock);
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (s_paired) {
        UNLOCK(s_lock);
        return ESP_ERR_INVALID_STATE;       /* unpair first: a second pairing must not silently replace the first */
    }
    if (s_job.pending || s_pair_state == PCLINK_PAIR_RUNNING) {
        UNLOCK(s_lock);
        return ESP_ERR_NOT_FINISHED;
    }
    memset(&s_job, 0, sizeof(s_job));
    s_job.pending = true;
    snprintf(s_job.code, sizeof(s_job.code), "%s", code);
    snprintf(s_job.host, sizeof(s_job.host), "%s", host ? host : "");
    snprintf(s_job.agent_id, sizeof(s_job.agent_id), "%s", agent_id ? agent_id : "");
    s_job.port = port;
    s_pair_state = PCLINK_PAIR_RUNNING;
    s_pair_error[0] = 0;
    UNLOCK(s_lock);
    kick();
    return ESP_OK;
}

esp_err_t pclink_unpair(void)
{
    if (!s_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    /* One step against a pairing commit (s_pair_lock): afterwards no job may store a record any more. The queued job is cancelled,
     * the running one is cut off (its socket) and, because the generation moved, can neither commit nor report. */
    LOCK(s_pair_lock);
    LOCK(s_lock);
    pl_wipe(&s_pair, sizeof(s_pair));
    s_paired = false;
    s_generation++;
    s_job.pending = false;
    if (s_pair_fd >= 0) {
        shutdown(s_pair_fd, SHUT_RDWR);
    }
    s_pair_state = PCLINK_PAIR_IDLE;
    s_pair_error[0] = 0;                    /* the failure of the attempt that is being forgotten */
    if (!s_disabled) {                      /* a failed crypto self-test stays visible: DISABLED and its reason survive */
        s_state = PCLINK_UNPAIRED;
        s_error[0] = 0;
    }
    UNLOCK(s_lock);
    const bool recorded = set_old_pairing_gone() == ESP_OK;
    esp_err_t r = pl_tokfile_delete(PCLINK_TOKEN_PATH) != 0 ? ESP_FAIL : recorded ? ESP_OK : ESP_ERR_NOT_FINISHED;
    UNLOCK(s_pair_lock);
    kick();
    revert_display();
    return r;
}

static bool target_matches(const char *target)
{
    if (!target || !target[0] || strcmp(target, "default") == 0 || strcmp(target, "*") == 0) {
        return true;
    }
    LOCK(s_lock);
    bool ok = s_paired && strcasecmp(target, s_pair.agent_name) == 0;
    UNLOCK(s_lock);
    return ok;
}

esp_err_t pclink_send(const char *target, const char *cmd, const pl_arg_t *args, size_t nargs, uint32_t wait)
{
    if (!s_lock || !cmd) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!target_matches(target)) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!pclink_connected()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_cmd_lock, pdMS_TO_TICKS(wait ? wait + 500 : 500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    xSemaphoreTake(s_resp_sem, 0);       /* forget a stale wake-up */
    LOCK(s_core_lock);
    s_wait.got = false;
    char id[24];
    pl_err_t e = s_core ? pl_core_send_cmd(s_core, cmd, args, nargs, id) : PL_E_INTERNAL;
    if (e == PL_OK && wait) {
        s_wait.active = true;
        s_wait.ok = false;
        s_wait.err[0] = 0;
        snprintf(s_wait.id, sizeof(s_wait.id), "%s", id);
    }
    UNLOCK(s_core_lock);
    esp_err_t r = ESP_OK;
    switch (e) {
    case PL_OK: break;
    case PL_E_RATE_LIMITED: r = ESP_ERR_NOT_FINISHED; break;
    case PL_E_NO_CLOCK: r = ESP_ERR_INVALID_STATE; break;
    case PL_E_TOO_LARGE: r = ESP_ERR_INVALID_SIZE; break;
    case PL_E_BAD_REQUEST: r = ESP_ERR_INVALID_ARG; break;
    default: r = ESP_FAIL; break;
    }
    if (r == ESP_OK && wait) {
        if (xSemaphoreTake(s_resp_sem, pdMS_TO_TICKS(wait)) != pdTRUE) {
            LOCK(s_core_lock);
            s_wait.active = false;
            UNLOCK(s_core_lock);
            r = ESP_ERR_TIMEOUT;
        } else {
            LOCK(s_core_lock);
            bool answered = s_wait.got;          /* this command's own answer arrived (also when the link dropped right after it) */
            bool ok = s_wait.ok;
            char err[33];
            snprintf(err, sizeof(err), "%s", s_wait.err);
            UNLOCK(s_core_lock);
            if (!answered) {
                r = ESP_ERR_INVALID_STATE;      /* woken by a disconnect */
            } else if (!ok) {
                ESP_LOGW(TAG, "%s refused by the agent: %s", cmd, err);
                r = ESP_FAIL;
            }
        }
    }
    xSemaphoreGive(s_cmd_lock);
    return r;
}

/* ------------------------------------------------------------------ display overlays */

static void merge_common(const pl_ov_view_t *v, bool *present, uint16_t *bg565, char *label, size_t lcap, uint8_t *lr, uint8_t *lg,
                         uint8_t *lb)
{
    if (v->has_label) {
        snprintf(label, lcap, "%s", v->label);
    }
    if (v->has_bg) {
        *bg565 = config_rgb565(v->bg[0], v->bg[1], v->bg[2]);
    }
    if (v->has_fg) {
        *lr = v->fg[0];
        *lg = v->fg[1];
        *lb = v->fg[2];
    }
    *present = true;
}

static bool str_is(const cJSON *a, const char *name, const char *want)
{
    const cJSON *v = cJSON_GetObjectItem(a, name);
    return cJSON_IsString(v) && strcmp(v->valuestring, want) == 0;
}

/* *mute: the action switches the sound of the PC off and on */
static bool key_has_pc_action(int idx, bool *mute)
{
    cJSON *a = config_dup_key_action(-1, idx);
    const bool r = str_is(a, "type", "pc");
    *mute = r && str_is(a, "cmd", "media") && str_is(a, "action", "mute");
    cJSON_Delete(a);
    return r;
}

/* Without the agent the knob does nothing: it has "pc" actions and nothing else */
static bool knob_is_pc_only(int knob_id)
{
    cJSON *dial = config_dup_knob_dial(-1, knob_id);
    bool pc = false, other = dial != NULL;
    cJSON_Delete(dial);
    static const config_knob_act_t evts[] = { CONFIG_KNOB_CW, CONFIG_KNOB_CCW, CONFIG_KNOB_PRESS };
    for (size_t i = 0; i < sizeof(evts) / sizeof(evts[0]) && !other; i++) {
        cJSON *a = config_dup_knob_action(-1, knob_id, evts[i]);
        if (a) {
            const bool is_pc = str_is(a, "type", "pc");
            pc = pc || is_pc;
            other = !is_pc;
        }
        cJSON_Delete(a);
    }
    return pc && !other;
}

static bool steps_volume(const cJSON *a)
{
    return pl_is_volume_step(a) && target_matches(cJSON_GetStringValue(cJSON_GetObjectItem(a, "target")));
}

/* Turning the knob changes the volume of this PC, and no service dial says what its side screen shows */
static bool knob_is_volume(int knob_id)
{
    cJSON *dial = config_dup_knob_dial(-1, knob_id);
    cJSON *cw = dial ? NULL : config_dup_knob_action(-1, knob_id, CONFIG_KNOB_CW);
    cJSON *ccw = dial ? NULL : config_dup_knob_action(-1, knob_id, CONFIG_KNOB_CCW);
    const bool r = steps_volume(cw) || steps_volume(ccw);
    cJSON_Delete(dial);
    cJSON_Delete(cw);
    cJSON_Delete(ccw);
    return r;
}

void pclink_apply_key(int idx, config_key_t *k, uint16_t *scratch)
{
    if (!s_lock || idx < 0) {
        return;
    }
    pl_ov_view_t v;
    LOCK(s_lock);
    bool got = idx < PL_KEY_COUNT && pl_ov_get(&s_ov, false, (uint32_t)idx, &v, (uint8_t *)scratch, PCLINK_IMG_BYTES_MAX);
    pclink_state_t st = s_state;
    bool paired = s_paired;
    const char muted = s_mute[0];   /* '1', '0' or 0 (unknown) */
    UNLOCK(s_lock);
    if (got) {
        if (!k->present) {
            k->label_r = k->label_g = k->label_b = 0xff;
            k->label_size = CONFIG_LABEL_MEDIUM;
            k->label_pos = CONFIG_LABEL_CENTER;
        }
        merge_common(&v, &k->present, &k->bg565, k->label, sizeof(k->label), &k->label_r, &k->label_g, &k->label_b);
        if (v.has_img) {
            k->image565 = scratch;
            k->image_gen = v.gen;
        }
        return;
    }
    bool mute;
    if (st == PCLINK_CONNECTED && k->state != CONFIG_STATE_UNKNOWN) {
        return;   /* nothing to add: do not copy the action for every redraw */
    }
    if (!key_has_pc_action(idx, &mute)) {
        return;
    }
    if (st == PCLINK_CONNECTED) {
        if (mute && muted) {   /* REQ-0042 */
            k->state = muted == '1' ? CONFIG_STATE_ON : CONFIG_STATE_OFF;
        }
    } else if (config_icon_builtin(k->icon)) {
        k->dimmed = true;   /* the icon still tells which key it is; grey tells that it does nothing */
    } else {
        /* #24: a key that talks to the agent says so while the agent cannot be reached, in the same grey as any other that does nothing (REQ-0063) */
        k->present = k->dimmed = k->notice = true;
        k->state = k->state == CONFIG_STATE_NONE ? CONFIG_STATE_NONE : CONFIG_STATE_UNKNOWN;
        snprintf(k->label, sizeof(k->label), "%s", paired ? "OFFLINE" : "NOT PAIRED");
    }
}

void pclink_apply_side(int knob_id, config_knob_disp_t *d, uint16_t *scratch)
{
    if (!s_lock || knob_id < 1 || knob_id > PL_KNOB_COUNT) {
        return;
    }
    pl_ov_view_t v;
    LOCK(s_lock);
    /* the agent numbers the slots 0..5, the hardware ids are 1..6 (1 TL, 2 CL, 3 BL, 4 TR, 5 CR, 6 BR) */
    bool got = pl_ov_get(&s_ov, true, (uint32_t)(knob_id - 1), &v, (uint8_t *)scratch, CONFIG_SIDE_ICON_BYTES);
    const bool reachable = s_state == PCLINK_CONNECTED;
    const int volume = s_volume;
    UNLOCK(s_lock);
    if (!got) {
        /* REQ-0064; not over a value or a text of the user's script */
        if (reachable && volume >= 0 && !d->has_value && !strcmp(d->label, d->base_label) && knob_is_volume(knob_id)) {
            d->present = d->has_value = true;
            d->value = volume;
            d->vmin = 0;
            d->vmax = 100;
        }
        if (!reachable && config_icon_builtin(d->icon)) {
            d->dimmed = knob_is_pc_only(knob_id);
        }
        return;
    }
    if (!d->present) {
        d->label_r = d->label_g = d->label_b = 0xff;
        d->label_size = CONFIG_LABEL_SMALL;
        d->label_pos = CONFIG_LABEL_CENTER;
    }
    merge_common(&v, &d->present, &d->bg565, d->label, sizeof(d->label), &d->label_r, &d->label_g, &d->label_b);
    if (v.has_img) {
        d->image565 = scratch;
        d->image_gen = v.gen;
    }
}
