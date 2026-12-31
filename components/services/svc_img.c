/*
 * Image helper (cover art): URL -> HTTPS download -> JPEG decode -> fit to a key -> PSRAM cache -> SD card (REQ-0059).
 *
 * svc_image_get() never blocks: a cache hit copies the 90x90 RGB565 picture, a miss queues it for the card worker, which reads it from the
 * card (svc_img_card.c), or hands it on to the network worker when it is not there; then a redraw is asked for. Two workers, so that what is
 * on the card does not wait for a download. Downloads do not take the io lock of a service: the pictures come from other servers than its
 * API, without its token. The network worker saves what it fetched to the card once nothing waits for it. The cache is keyed by the picture
 * (svc_img_key), so a track change only refetches when the album changes. A URL that failed is not retried for a minute. Pictures: the JPEG
 * (<= 256 KB, baseline; tjpgd cannot decode progressive files) is decoded at the largest 1/2^n scale that still covers a key, fitted whole
 * into 90x90 by svc_img_fit_rgb565() and stored in PSRAM.
 */
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <errno.h>
#include <sys/stat.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "jpeg_decoder.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "config.h"
#include "services_internal.h"
#include "storage.h"
#include "svc_img_card.h"
#include "svc_img_core.h"

static const char *TAG = "svc_img";

#define IMG_SLOTS      96            /* a few pages full of covers, and the playlists on the way of a knob: 1.5 MB when all are used */
#define IMG_JPEG_MAX   SVC_HTTP_LIMITED_MAX   /* the own pictures of playlists come only as 640 px */
#define IMG_DIM_MAX    2048          /* refuse bigger pictures: the decode buffer is w*h*2 bytes */
#define IMG_RETRY_US   (60 * 1000000LL)
#define IMG_BUSY_RETRY_US (4 * 1000000LL)
#define IMG_FAILS      16

static SemaphoreHandle_t s_mx;
static StaticSemaphore_t s_mx_buf;
static svc_imgc_slot_t s_slot[IMG_SLOTS];
static uint16_t *s_pix[IMG_SLOTS];         /* PSRAM, SVC_FACE_PIXELS each, allocated on first use of the slot */
static uint32_t s_clock;
static bool s_unsaved[IMG_SLOTS];          /* fetched, not yet written to the card */
static uint32_t s_at[IMG_SLOTS];           /* when it was fetched (unix time), 0 = before the clock was set */
enum { CARD, NET, WORKERS };
static svc_imgq_t s_q[WORKERS];            /* what waits for the card worker, and what is not on the card */
static int64_t s_put_us;                   /* when s_q[NET] last changed */
#define IMG_SETTLE_US (150 * 1000LL)       /* a knob that turns on does not start a download at every step: the picture it stops at would wait for it */
static uint64_t s_inflight[WORKERS];       /* key being fetched (0 = none) */
static uint32_t s_epoch;                   /* bumped by svc_image_forget(): what was fetched before is not stored */
static bool s_blocked;                     /* nobody is linked: a redraw that still shows the last account must not fetch its pictures again */
static struct { uint64_t key; int64_t until_us; } s_fail[IMG_FAILS];
static int s_fail_next;
static TaskHandle_t s_task[WORKERS];
static volatile bool s_redraw_pending;
static int64_t s_retry_wake_us;            /* earliest failure deadline not yet announced with a redraw (0 = none); under s_mx */
#define IMG_WORK_RETRY_MS 2000             /* the work buffer could not be allocated: look again after this (ms) */
static bool s_enabled;                     /* services_start(): the workers may exist (they need the config lock) */

/* ---- the card (s_mx; the file itself: storage_lock()) ---- */
#define CARD_DIR  STORAGE_DATA_DIR "/cache"
#define CARD_PATH CARD_DIR "/covers.bin"
#define CARD_NVS  "img_card"
#define CARD_NVS_KEY "k"
#define CARD_CLOCK_WAIT_MS 5000            /* fetched before the clock was set: saved later */
#define SWEEP_MS (3600 * 1000)             /* how often pictures that are too old are looked for */
static svc_card_slot_t *s_card;            /* what the file holds, SVC_CARD_SLOTS; NULL = no memory */
static svc_card_secret_t s_secret;
static enum { CARD_OFF, CARD_NO_FILE, CARD_READY } s_card_state;   /* OFF: before it was looked at, and after an error, until the next start */
_Static_assert(SVC_CARD_PIX_BYTES == SVC_FACE_PIXELS * sizeof(uint16_t), "a picture as it is drawn");

static uint32_t clock_now(void)
{
    const time_t t = time(NULL);
    return t >= (time_t)SVC_CARD_CLOCK_SET ? (uint32_t)t : 0;
}

static bool failed_recently(uint64_t key, int64_t now)
{
    for (int i = 0; i < IMG_FAILS; i++) {
        if (s_fail[i].key == key && now < s_fail[i].until_us) {
            return true;
        }
    }
    return false;
}

static void note_fail(uint64_t key, int64_t until_us)
{
    if (s_retry_wake_us == 0 || until_us < s_retry_wake_us) {
        s_retry_wake_us = until_us;   /* the picture is asked for again by a redraw at that time (the cache has no other trigger) */
    }
    for (int i = 0; i < IMG_FAILS; i++) {
        if (s_fail[i].key == key) {
            s_fail[i].until_us = until_us;
            return;
        }
    }
    s_fail[s_fail_next].key = key;
    s_fail[s_fail_next].until_us = until_us;
    s_fail_next = (s_fail_next + 1) % IMG_FAILS;
}

bool svc_image_cached(const char *url)
{
    if (!s_mx || !svc_img_url_ok(url)) {
        return false;
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    int i = svc_imgc_find(s_slot, IMG_SLOTS, svc_img_key(url));
    bool hit = i >= 0 && s_pix[i];
    xSemaphoreGive(s_mx);
    return hit;
}

/* Decode jpeg into a SVC_FACE_W x SVC_FACE_H picture. */
static esp_err_t decode_fit(const uint8_t *jpeg, size_t len, uint16_t *dst)
{
    esp_jpeg_image_cfg_t cfg = {
        .indata = (uint8_t *)jpeg,
        .indata_size = (uint32_t)len,
        .out_format = JPEG_IMAGE_FORMAT_RGB565,
        .out_scale = JPEG_IMAGE_SCALE_0,
    };
    esp_jpeg_image_output_t info;
    esp_err_t e = esp_jpeg_get_image_info(&cfg, &info);
    if (e != ESP_OK || info.width == 0 || info.height == 0 || info.width > IMG_DIM_MAX || info.height > IMG_DIM_MAX) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    cfg.out_scale = (esp_jpeg_image_scale_t)svc_img_pick_scale(info.width, info.height, SVC_FACE_W > SVC_FACE_H ? SVC_FACE_W : SVC_FACE_H);
    e = esp_jpeg_get_image_info(&cfg, &info);
    if (e != ESP_OK || info.output_len == 0 || info.output_len > (size_t)IMG_DIM_MAX * IMG_DIM_MAX * 2) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    uint8_t *out = heap_caps_malloc(info.output_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) {
        return ESP_ERR_NO_MEM;
    }
    cfg.outbuf = out;
    cfg.outbuf_size = (uint32_t)info.output_len;
    e = esp_jpeg_decode(&cfg, &info);
    if (e == ESP_OK && (size_t)info.width * info.height * 2 > info.output_len) {
        e = ESP_ERR_INVALID_SIZE;
    }
    if (e == ESP_OK && !svc_img_fit_rgb565((const uint16_t *)out, info.width, info.height, dst, SVC_FACE_W, SVC_FACE_H)) {
        e = ESP_ERR_INVALID_ARG;
    }
    heap_caps_free(out);
    return e;
}

/* unsaved: it goes to the card later. epoch: s_epoch when it was asked for. */
static bool store(uint64_t key, const uint16_t *pix, uint32_t at, bool unsaved, uint32_t epoch)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    int i = epoch == s_epoch ? svc_imgc_find(s_slot, IMG_SLOTS, key) : -1;
    if (i < 0 && epoch == s_epoch) {
        i = svc_imgc_victim(s_slot, IMG_SLOTS);
    }
    if (i >= 0 && !s_pix[i]) {
        s_pix[i] = heap_caps_malloc(SVC_FACE_PIXELS * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    const bool ok = i >= 0 && s_pix[i];
    if (ok) {
        memcpy(s_pix[i], pix, SVC_FACE_PIXELS * sizeof(uint16_t));
        s_slot[i].key = key;
        s_slot[i].used = ++s_clock;
        s_unsaved[i] = unsaved;
        s_at[i] = at;
    }
    xSemaphoreGive(s_mx);
    return ok;
}

static void ask_redraw(void)
{
    if (config_request_redraw() != ESP_OK) {
        s_redraw_pending = true;   /* queue full: the network worker asks again */
        xTaskNotifyGive(s_task[NET]);
    }
}

/* ---- AES-256-GCM for svc_img_card.c ---- */

static bool gcm(bool seal, const uint8_t key[32], const uint8_t iv[12], const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t n,
                uint8_t *out, size_t cap)
{
    psa_key_attributes_t at = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&at, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&at, 256);
    psa_set_key_usage_flags(&at, seal ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&at, PSA_ALG_GCM);
    psa_key_id_t id;
    if (psa_crypto_init() != PSA_SUCCESS || psa_import_key(&at, key, 32, &id) != PSA_SUCCESS) {
        return false;
    }
    size_t len = 0;
    const psa_status_t e = seal ? psa_aead_encrypt(id, PSA_ALG_GCM, iv, 12, aad, aad_len, in, n, out, cap, &len)
                                : psa_aead_decrypt(id, PSA_ALG_GCM, iv, 12, aad, aad_len, in, n, out, cap, &len);
    psa_destroy_key(id);
    return e == PSA_SUCCESS && len == cap;
}

bool svc_card_seal(const uint8_t key[32], const uint8_t iv[12], const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t n, uint8_t *out)
{
    return gcm(true, key, iv, aad, aad_len, in, n, out, n + 16);
}

bool svc_card_unseal(const uint8_t key[32], const uint8_t iv[12], const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t n, uint8_t *out)
{
    return gcm(false, key, iv, aad, aad_len, in, n + 16, out, n);
}

bool svc_card_random(uint8_t *out, size_t n)
{
    return psa_crypto_init() == PSA_SUCCESS && psa_generate_random(out, n) == PSA_SUCCESS;
}

/* ---- the card ---- */

static bool secret_load(svc_card_secret_t *k)
{
    nvs_handle_t h;
    size_t n = sizeof(*k);
    if (nvs_open(CARD_NVS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    const bool ok = nvs_get_blob(h, CARD_NVS_KEY, k, &n) == ESP_OK && n == sizeof(*k);
    nvs_close(h);
    return ok;
}

/* A new one, or none at all (k NULL; nothing is written when there was none). */
static bool secret_save(svc_card_secret_t *k)
{
    nvs_handle_t h;
    svc_card_secret_t old;
    if (!k && !secret_load(&old)) {
        return true;
    }
    if ((k && !svc_card_random((uint8_t *)k, sizeof(*k))) || nvs_open(CARD_NVS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    const esp_err_t e = k ? nvs_set_blob(h, CARD_NVS_KEY, k, sizeof(*k)) : nvs_erase_key(h, CARD_NVS_KEY);
    const bool ok = e == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

/* The card refused something: the pictures are only kept in memory until the next start. Nothing the user made is lost, so unlike for the
 * settings the device does not look for a pulled card. */
static void card_failed(const char *what)
{
    ESP_LOGW(TAG, "%s: pictures are not kept on the card", what);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_card_state = CARD_OFF;
    memset(s_unsaved, 0, sizeof(s_unsaved));
    xSemaphoreGive(s_mx);
}

/* Card worker, once: which pictures are there? */
static void card_start(void)
{
    svc_card_slot_t *t = heap_caps_calloc(SVC_CARD_SLOTS, sizeof(*t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    svc_card_secret_t k = { 0 };
    if (!t) {
        return;
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    const uint32_t epoch = s_epoch;
    xSemaphoreGive(s_mx);
    const svc_card_result_t r = secret_load(&k) ? svc_card_scan(CARD_PATH, &k, t) : SVC_CARD_NONE;
    if (r == SVC_CARD_FAILED) {
        ESP_LOGW(TAG, "the pictures on the card cannot be read");
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_card = t;
    if (epoch != s_epoch) {   /* svc_image_forget() meanwhile */
        memset(t, 0, sizeof(*t) * SVC_CARD_SLOTS);
        s_card_state = CARD_NO_FILE;
    } else {
        s_secret = k;
        s_card_state = r == SVC_CARD_OK ? CARD_READY : r == SVC_CARD_NONE ? CARD_NO_FILE : CARD_OFF;
    }
    xSemaphoreGive(s_mx);
    memset(&k, 0, sizeof(k));
}

/* The picture from the card into work; *at: when it was fetched. */
static bool card_load(uint64_t key, uint16_t *work, uint32_t *at)
{
    svc_card_secret_t k;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    const int i = s_card_state == CARD_READY ? svc_card_find(s_card, SVC_CARD_SLOTS, key, clock_now()) : -1;
    const uint32_t epoch = s_epoch;
    k = s_secret;
    *at = i >= 0 ? s_card[i].at : 0;
    xSemaphoreGive(s_mx);
    if (i < 0) {
        return false;
    }
    const svc_card_result_t r = svc_card_read(CARD_PATH, &k, i, key, work);
    if (r != SVC_CARD_OK) {
        xSemaphoreTake(s_mx, portMAX_DELAY);
        if (epoch == s_epoch && s_card[i].key == key) {
            s_card[i].key = 0;
        }
        xSemaphoreGive(s_mx);
        if (r == SVC_CARD_FAILED) {
            card_failed("reading");
        }
    }
    return r == SVC_CARD_OK;
}

/* Network worker: drop the pictures that may not be kept any longer, in the memory and on the card (REQ-0059). false: not to the end,
 * because somebody waits for a picture. */
static bool sweep(void)
{
    const uint32_t now = clock_now();
    if (!now) {
        return false;
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    for (int i = 0; i < IMG_SLOTS; i++) {
        const svc_card_slot_t m = { s_slot[i].key, s_at[i] };
        if (m.key && !m.at) {
            s_at[i] = now;
        } else if (m.key && svc_card_expired(&m, now)) {
            s_slot[i].key = 0;
            s_unsaved[i] = false;
        }
    }
    xSemaphoreGive(s_mx);
    for (int i = 0; i < SVC_CARD_SLOTS; i++) {
        xSemaphoreTake(s_mx, portMAX_DELAY);
        const svc_card_slot_t c = s_card && s_card_state == CARD_READY ? s_card[i] : (svc_card_slot_t){ 0 };
        const bool busy = s_q[NET].n > 0;
        xSemaphoreGive(s_mx);
        if (busy) {
            return false;
        }
        if (!c.key || !svc_card_expired(&c, now)) {
            continue;
        }
        if (svc_card_wipe(CARD_PATH, i) == SVC_CARD_FAILED) {
            card_failed("deleting");
            return true;
        }
        xSemaphoreTake(s_mx, portMAX_DELAY);
        if (s_card[i].key == c.key && s_card[i].at == c.at) {
            s_card[i].key = 0;
        }
        xSemaphoreGive(s_mx);
    }
    return true;
}

/* s_mx held: a fetched picture that can be written to the card now, or -1. */
static int unsaved(void)
{
    for (int i = 0; s_card && s_card_state != CARD_OFF && i < IMG_SLOTS; i++) {
        if (s_unsaved[i] && s_slot[i].key && s_pix[i]) {
            return i;
        }
    }
    return -1;
}

/* Network worker, nothing waits for it: write one picture to the card. false: there is nothing to do (now). */
static bool card_save(uint16_t *work)
{
    const uint32_t now = clock_now();
    if (!now) {
        return false;
    }
    svc_card_secret_t k;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    const int i = s_q[NET].n == 0 ? unsaved() : -1;   /* a candidate may still wait for its knob to rest */
    if (i < 0) {
        xSemaphoreGive(s_mx);
        return false;
    }
    const uint64_t key = s_slot[i].key;
    s_at[i] = s_at[i] ? s_at[i] : now;
    const uint32_t epoch = s_epoch, fetched = s_at[i];
    const bool fresh = s_card_state == CARD_NO_FILE;
    memcpy(work, s_pix[i], SVC_FACE_PIXELS * sizeof(uint16_t));
    s_unsaved[i] = false;
    k = s_secret;
    xSemaphoreGive(s_mx);
    if (fresh) {
        /* the secret last: a card that is full must not cost a write to the flash at every start */
        if ((mkdir(CARD_DIR, 0755) != 0 && errno != EEXIST) || svc_card_create(CARD_PATH) != SVC_CARD_OK || !secret_save(&k)) {
            svc_card_delete(CARD_PATH);
            card_failed("creating the file");
            return true;
        }
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (epoch != s_epoch) {   /* svc_image_forget() meanwhile */
        xSemaphoreGive(s_mx);
        if (fresh) {   /* perhaps before the secret and the file were there: made anew for the next picture */
            secret_save(NULL);
            svc_card_delete(CARD_PATH);
        }
        return true;
    }
    if (fresh) {
        memset(s_card, 0, sizeof(*s_card) * SVC_CARD_SLOTS);
        s_secret = k;
        s_card_state = CARD_READY;
    }
    int at = svc_card_find(s_card, SVC_CARD_SLOTS, key, 0);
    at = at < 0 ? svc_card_victim(s_card, SVC_CARD_SLOTS) : at;
    s_card[at].key = 0;
    xSemaphoreGive(s_mx);
    const svc_card_result_t r = svc_card_write(CARD_PATH, &k, at, key, fetched, work);
    memset(&k, 0, sizeof(k));
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (epoch == s_epoch) {
        if (r == SVC_CARD_OK) {
            s_card[at] = (svc_card_slot_t){ key, fetched };
        } else if (r == SVC_CARD_NONE) {
            s_card_state = CARD_NO_FILE;   /* the user deleted all data */
        }
    }
    xSemaphoreGive(s_mx);
    if (r == SVC_CARD_FAILED) {
        card_failed("writing");
    }
    return true;
}

void svc_image_forget(bool linked)
{
    if (!s_mx) {
        return;
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_epoch++;
    s_blocked = !linked;
    for (int i = 0; i < IMG_SLOTS; i++) {
        s_slot[i].key = 0;
        s_unsaved[i] = false;
    }
    for (int w = 0; w < WORKERS; w++) {
        s_q[w].n = 0;
    }
    memset(&s_secret, 0, sizeof(s_secret));
    if (s_card) {
        memset(s_card, 0, sizeof(*s_card) * SVC_CARD_SLOTS);
    }
    if (s_card_state == CARD_READY) {
        s_card_state = CARD_NO_FILE;
    }
    xSemaphoreGive(s_mx);
    secret_save(NULL);   /* whatever is left on the card cannot be read any more */
    svc_card_delete(CARD_PATH);
}

/* ---- the workers ---- */

static void run_job(const svc_imgq_job_t *j, uint16_t *work, uint32_t epoch)
{
    const int64_t t0 = esp_timer_get_time();
    svc_resp_t r = { 0 };
    esp_err_t e = services_network_ready() ? svc_http_get_limited(j->url, IMG_JPEG_MAX, 0, &r) : ESP_ERR_INVALID_STATE;
    if (e == ESP_ERR_INVALID_STATE) {   /* no IP yet, or earlier requests are still draining: look again shortly, not a failure of the picture */
        xSemaphoreTake(s_mx, portMAX_DELAY);
        note_fail(j->key, t0 + IMG_BUSY_RETRY_US);
        xSemaphoreGive(s_mx);
        return;
    }
    bool ok = false;
    if (e == ESP_OK) {
        const int64_t t1 = esp_timer_get_time();
        if (r.status == 200 && r.len > 0) {
            e = decode_fit((const uint8_t *)r.body, r.len, work);
            ok = e == ESP_OK;
            if (!ok) {
                ESP_LOGW(TAG, "decode failed: %s", esp_err_to_name(e));
            }
        } else {
            ESP_LOGW(TAG, "cover art HTTP %d", r.status);
        }
        if (ok) {
            ESP_LOGI(TAG, "picture fetched: %d ms (%s %d ms), decoded: %d ms, %u bytes", (int)((t1 - t0) / 1000),
                     r.connect_ms < 0 ? "connection kept" : "connecting", r.connect_ms < 0 ? 0 : r.connect_ms,
                     (int)((esp_timer_get_time() - t1) / 1000), (unsigned)r.len);
        }
        svc_resp_free(&r);
    } else {
        ESP_LOGW(TAG, "cover art fetch: %s", esp_err_to_name(e));
    }
    if (ok) {
        if (store(j->key, work, clock_now(), true, epoch) || epoch != s_epoch) {   /* after svc_image_forget(): whoever shows it now asks again */
            ask_redraw();
        }
    } else {
        xSemaphoreTake(s_mx, portMAX_DELAY);
        note_fail(j->key, esp_timer_get_time() + IMG_RETRY_US);
        xSemaphoreGive(s_mx);
    }
}

/* s_mx held: how long to leave the first job alone, 0 = take it now. */
static int64_t settle_us(void)
{
    const int64_t left = s_q[NET].n > 0 && s_q[NET].j[0].chooser ? s_put_us + IMG_SETTLE_US - esp_timer_get_time() : 0;
    return left > 0 ? left : 0;
}

/* How long the network worker may sleep: a pending redraw, the next retry deadline, a picture to save once the clock is set, or a failed
 * work-buffer allocation with jobs waiting. */
static TickType_t worker_wait(const uint16_t *work)
{
    TickType_t w = pdMS_TO_TICKS(clock_now() ? SWEEP_MS : 60 * 1000);
    if (s_redraw_pending) {
        w = pdMS_TO_TICKS(300);
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (s_retry_wake_us) {
        int64_t left = s_retry_wake_us - esp_timer_get_time();
        TickType_t t = left <= 0 ? 0 : pdMS_TO_TICKS((left + 999) / 1000) + 1;
        w = t < w ? t : w;
    }
    if (unsaved() >= 0) {
        TickType_t t = pdMS_TO_TICKS(CARD_CLOCK_WAIT_MS);
        w = t < w ? t : w;
    }
    if (!work && s_q[NET].n > 0) {
        TickType_t t = pdMS_TO_TICKS(IMG_WORK_RETRY_MS);
        w = t < w ? t : w;
    }
    if (work && s_q[NET].n > 0) {   /* it rested until now: perhaps no longer */
        const int64_t settle = settle_us();
        TickType_t t = settle ? pdMS_TO_TICKS(settle / 1000) + 1 : 0;
        w = t < w ? t : w;
    }
    xSemaphoreGive(s_mx);
    return w;
}

/* A retry deadline passed: ask for a redraw so that the key asks for its picture again; arm the next later deadline. */
static void retry_due(void)
{
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (s_retry_wake_us && now >= s_retry_wake_us) {
        int64_t next = 0;
        for (int i = 0; i < IMG_FAILS; i++) {
            if (s_fail[i].until_us > now && (next == 0 || s_fail[i].until_us < next)) {
                next = s_fail[i].until_us;
            }
        }
        s_retry_wake_us = next;
        s_redraw_pending = true;
    }
    xSemaphoreGive(s_mx);
}

/* The next job of worker w, or false. */
static bool take_job(int w, svc_imgq_job_t *j, uint32_t *epoch)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    const bool have = !(w == NET && settle_us()) && svc_imgq_take(&s_q[w], j);
    if (have) {
        s_inflight[w] = j->key;
        *epoch = s_epoch;
    }
    xSemaphoreGive(s_mx);
    return have;
}

static void job_done(int w)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_inflight[w] = 0;
    xSemaphoreGive(s_mx);
}

static uint16_t *work_buf(void)
{
    return heap_caps_malloc(SVC_FACE_PIXELS * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void card_worker(void *arg)
{
    (void)arg;
    static svc_imgq_job_t j;   /* this task only; not on its stack */
    uint16_t *work = NULL;
    uint32_t epoch, at;
    card_start();
    for (;;) {
        while (take_job(CARD, &j, &epoch)) {
            work = work ? work : work_buf();
            if (work && card_load(j.key, work, &at) && store(j.key, work, at, false, epoch)) {
                job_done(CARD);
                ask_redraw();
                continue;
            }
            xSemaphoreTake(s_mx, portMAX_DELAY);
            s_inflight[CARD] = 0;
            const bool put = epoch == s_epoch && s_inflight[NET] != j.key && svc_imgc_find(s_slot, IMG_SLOTS, j.key) < 0 &&
                             !failed_recently(j.key, esp_timer_get_time()) && svc_imgq_put(&s_q[NET], j.key, j.url, j.chooser);
            if (put) {
                s_put_us = esp_timer_get_time();
            }
            xSemaphoreGive(s_mx);
            if (put) {
                xTaskNotifyGive(s_task[NET]);
            }
        }
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

static void net_worker(void *arg)
{
    (void)arg;
    static svc_imgq_job_t j;
    uint16_t *work = NULL;
    uint32_t epoch;
    int64_t swept = 0;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, worker_wait(work));
        retry_due();
        do {
            work = work ? work : work_buf();   /* retried on every round: a failure must not make the worker drop jobs for good */
            while (work && take_job(NET, &j, &epoch)) {
                run_job(&j, work, epoch);
                job_done(NET);
            }
            if (s_redraw_pending && config_request_redraw() == ESP_OK) {
                s_redraw_pending = false;   /* queue full: asked again on the next round */
            }
        } while (work && card_save(work));
        if ((!swept || esp_timer_get_time() - swept >= SWEEP_MS * 1000LL) && sweep()) {
            swept = esp_timer_get_time();
        }
    }
}

/* s_mx held. The handles are set before a worker runs: it takes s_mx first. */
static bool workers_start(void)
{
    if (!s_task[NET] && xTaskCreate(net_worker, "svc_img", 8192, NULL, 3, &s_task[NET]) != pdPASS) {
        s_task[NET] = NULL;
    }
    if (s_task[NET] && !s_task[CARD] && xTaskCreate(card_worker, "svc_img_card", 8192, NULL, 3, &s_task[CARD]) != pdPASS) {
        s_task[CARD] = NULL;
    }
    return s_task[CARD] != NULL;
}

static bool image_get(const char *url, uint16_t *out, int chooser)
{
    if (!s_mx || !out || !svc_img_url_ok(url)) {
        return false;
    }
    uint64_t key = svc_img_key(url);
    int64_t now = esp_timer_get_time();
    bool wake = false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (chooser) {
        svc_imgq_drop(&s_q[CARD], chooser, key);   /* also when this one needs no download */
        svc_imgq_drop(&s_q[NET], chooser, key);
    }
    int i = svc_imgc_find(s_slot, IMG_SLOTS, key);
    if (i >= 0 && s_pix[i]) {
        memcpy(out, s_pix[i], SVC_FACE_PIXELS * sizeof(uint16_t));
        s_slot[i].used = ++s_clock;
        xSemaphoreGive(s_mx);
        return true;
    }
    if (s_inflight[CARD] != key && s_inflight[NET] != key && s_enabled && !s_blocked && !failed_recently(key, now) && svc_imgq_put(&s_q[CARD], key, url, chooser)) {
        wake = workers_start();
        if (!wake) {
            s_q[CARD].n = 0;   /* nothing would ever fetch it */
        }
    }
    xSemaphoreGive(s_mx);
    if (wake) {
        xTaskNotifyGive(s_task[CARD]);
    }
    return false;
}

bool svc_image_get(const char *url, uint16_t *out)
{
    return image_get(url, out, 0);
}

bool svc_image_get_choosing(const char *url, uint16_t *out, int knob)
{
    return image_get(url, out, knob);
}

void svc_image_chosen(int knob)
{
    if (!s_mx || knob <= 0) {
        return;
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    svc_imgq_drop(&s_q[CARD], knob, 0);
    svc_imgq_drop(&s_q[NET], knob, 0);
    xSemaphoreGive(s_mx);
}

void svc_img_init(void)
{
    if (!s_mx) {
        s_mx = xSemaphoreCreateMutexStatic(&s_mx_buf);
    }
}

void svc_img_start(void)
{
    svc_card_secret_t k;
    s_enabled = true;
    if (secret_load(&k)) {   /* pictures on the card: the old ones are deleted also when nobody asks for one (REQ-0059) */
        memset(&k, 0, sizeof(k));
        xSemaphoreTake(s_mx, portMAX_DELAY);
        workers_start();
        xSemaphoreGive(s_mx);
    }
}
