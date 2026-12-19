/*
 * Image helper (cover art): URL -> HTTPS download -> JPEG decode -> fit to a key -> small PSRAM cache.
 *
 * svc_image_get() never blocks on the network: a cache hit copies the 90x90 RGB565 picture, a miss queues a fetch that a single
 * worker task runs under the owning service's io lock (one request at a time per service, like every other request of it), then
 * asks for a redraw. The cache is keyed by the URL (svc_img_key), so a track change only refetches when the album changes. A URL
 * that failed is not retried for a minute. Pictures: the JPEG (<= 64 KB, baseline; tjpgd cannot decode progressive files) is
 * decoded at the largest 1/2^n scale that still covers a key, fitted to 90x90 by svc_img_fit_rgb565() and stored in PSRAM.
 */
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "jpeg_decoder.h"
#include "config.h"
#include "services_internal.h"
#include "svc_img_core.h"

static const char *TAG = "svc_img";

#define IMG_SLOTS      16            /* 11 track-list covers + now playing + a few spare */
#define IMG_QUEUE      16
#define IMG_JPEG_MAX   (64 * 1024)
#define IMG_DIM_MAX    2048          /* refuse bigger pictures: the decode buffer is w*h*2 bytes */
#define IMG_LOCK_WAIT_MS 3000
#define IMG_RETRY_US   (60 * 1000000LL)
#define IMG_BUSY_RETRY_US (4 * 1000000LL)
#define IMG_FAILS      16

typedef struct {
    uint64_t key;
    const svc_service_t *owner;
    char url[SVC_IMG_URL_MAX];
} job_t;

static SemaphoreHandle_t s_mx;
static StaticSemaphore_t s_mx_buf;
static svc_imgc_slot_t s_slot[IMG_SLOTS];
static uint16_t *s_pix[IMG_SLOTS];         /* PSRAM, SVC_FACE_PIXELS each, allocated on first use of the slot */
static uint32_t s_clock;
static job_t s_q[IMG_QUEUE];
static int s_nq;
static uint64_t s_inflight;                /* key being fetched (0 = none) */
static struct { uint64_t key; int64_t until_us; } s_fail[IMG_FAILS];
static int s_fail_next;
static TaskHandle_t s_task;
static bool s_redraw_pending;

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

static void store(uint64_t key, const uint16_t *pix)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    int i = svc_imgc_find(s_slot, IMG_SLOTS, key);
    if (i < 0) {
        i = svc_imgc_victim(s_slot, IMG_SLOTS);
    }
    if (i >= 0 && !s_pix[i]) {
        s_pix[i] = heap_caps_malloc(SVC_FACE_PIXELS * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (i >= 0 && s_pix[i]) {
        memcpy(s_pix[i], pix, SVC_FACE_PIXELS * sizeof(uint16_t));
        s_slot[i].key = key;
        s_slot[i].used = ++s_clock;
    }
    xSemaphoreGive(s_mx);
}

static void run_job(const job_t *j, uint16_t *work)
{
    int64_t now = esp_timer_get_time();
    if (svc_io_lock(j->owner, IMG_LOCK_WAIT_MS) != ESP_OK) {
        xSemaphoreTake(s_mx, portMAX_DELAY);
        note_fail(j->key, now + IMG_BUSY_RETRY_US);   /* the service is busy: try again shortly, not a failure of the picture */
        xSemaphoreGive(s_mx);
        return;
    }
    svc_resp_t r;
    esp_err_t e = svc_http_get_limited(j->url, IMG_JPEG_MAX, 0, &r);
    svc_io_unlock(j->owner);
    bool ok = false;
    if (e == ESP_OK) {
        if (r.status == 200 && r.len > 0) {
            e = decode_fit((const uint8_t *)r.body, r.len, work);
            ok = e == ESP_OK;
            if (!ok) {
                ESP_LOGW(TAG, "decode failed: %s", esp_err_to_name(e));
            }
        } else {
            ESP_LOGW(TAG, "cover art HTTP %d", r.status);
        }
        svc_resp_free(&r);
    } else {
        ESP_LOGW(TAG, "cover art fetch: %s", esp_err_to_name(e));
    }
    if (ok) {
        store(j->key, work);
        s_redraw_pending = true;
    } else {
        xSemaphoreTake(s_mx, portMAX_DELAY);
        note_fail(j->key, esp_timer_get_time() + IMG_RETRY_US);
        xSemaphoreGive(s_mx);
    }
}

static void worker(void *arg)
{
    (void)arg;
    uint16_t *work = heap_caps_malloc(SVC_FACE_PIXELS * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    for (;;) {
        ulTaskNotifyTake(pdTRUE, s_redraw_pending ? pdMS_TO_TICKS(300) : portMAX_DELAY);
        for (;;) {
            job_t j = { 0 };
            xSemaphoreTake(s_mx, portMAX_DELAY);
            bool have = s_nq > 0;
            if (have) {
                j = s_q[0];
                memmove(&s_q[0], &s_q[1], sizeof(s_q[0]) * (size_t)(s_nq - 1));
                s_nq--;
                s_inflight = j.key;
            }
            xSemaphoreGive(s_mx);
            if (!have) {
                break;
            }
            if (work) {
                run_job(&j, work);
            }
            xSemaphoreTake(s_mx, portMAX_DELAY);
            s_inflight = 0;
            xSemaphoreGive(s_mx);
            if (s_redraw_pending && config_request_redraw() == ESP_OK) {
                s_redraw_pending = false;   /* queue full: asked again on the next round */
            }
        }
        if (s_redraw_pending && config_request_redraw() == ESP_OK) {
            s_redraw_pending = false;
        }
    }
}

bool svc_image_get(const svc_service_t *owner, const char *url, uint16_t *out)
{
    if (!s_mx || !owner || !out || !svc_img_url_ok(url)) {
        return false;
    }
    uint64_t key = svc_img_key(url);
    int64_t now = esp_timer_get_time();
    bool wake = false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    int i = svc_imgc_find(s_slot, IMG_SLOTS, key);
    if (i >= 0 && s_pix[i]) {
        memcpy(out, s_pix[i], SVC_FACE_PIXELS * sizeof(uint16_t));
        s_slot[i].used = ++s_clock;
        xSemaphoreGive(s_mx);
        return true;
    }
    bool queued = s_inflight == key;
    for (int q = 0; q < s_nq && !queued; q++) {
        queued = s_q[q].key == key;
    }
    if (!queued && !failed_recently(key, now) && s_nq < IMG_QUEUE) {
        s_q[s_nq].key = key;
        s_q[s_nq].owner = owner;
        strlcpy(s_q[s_nq].url, url, sizeof(s_q[s_nq].url));
        s_nq++;
        wake = true;
        if (!s_task && xTaskCreate(worker, "svc_img", 8192, NULL, 3, &s_task) != pdPASS) {
            s_task = NULL;
            s_nq--;   /* no worker: nothing will ever fetch it */
            wake = false;
        }
    }
    xSemaphoreGive(s_mx);
    if (wake) {
        xTaskNotifyGive(s_task);
    }
    return false;
}

void svc_img_init(void)
{
    if (!s_mx) {
        s_mx = xSemaphoreCreateMutexStatic(&s_mx_buf);
    }
}
