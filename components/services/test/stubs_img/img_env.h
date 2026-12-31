/* Host-test stand-in of the platform for svc_img.c: tasks are threads, the clock moves only when the test says so (test_svc_img.c). */
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include "esp_err.h"
#include "esp_log.h"

#define portMAX_DELAY 0xffffffffu
#define pdTRUE 1
#define pdPASS 1
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
typedef uint32_t TickType_t;
typedef pthread_mutex_t StaticSemaphore_t;
typedef pthread_mutex_t *SemaphoreHandle_t;
typedef struct env_task *TaskHandle_t;
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *b);
void xSemaphoreTake(SemaphoreHandle_t m, TickType_t wait);
void xSemaphoreGive(SemaphoreHandle_t m);
int xTaskCreate(void (*fn)(void *), const char *name, int stack, void *arg, int prio, TaskHandle_t *out);
uint32_t ulTaskNotifyTake(int clear, TickType_t wait);
void xTaskNotifyGive(TaskHandle_t t);

int64_t esp_timer_get_time(void);
time_t env_time(time_t *t);
#define time env_time

#define MALLOC_CAP_SPIRAM 0
#define MALLOC_CAP_8BIT 0
#define heap_caps_malloc(n, caps) malloc(n)
#define heap_caps_calloc(n, size, caps) calloc(n, size)
#define heap_caps_free(p) free(p)

typedef int nvs_handle_t;
enum { NVS_READONLY, NVS_READWRITE };
esp_err_t nvs_open(const char *ns, int mode, nvs_handle_t *h);
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *n);
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *in, size_t n);
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key);
#define nvs_commit(h) ((void)(h), ESP_OK)
#define nvs_close(h) ((void)(h))

#define ESP_ERR_INVALID_RESPONSE 0x108
typedef enum { JPEG_IMAGE_FORMAT_RGB565 } esp_jpeg_image_format_t;
typedef enum { JPEG_IMAGE_SCALE_0 } esp_jpeg_image_scale_t;
typedef struct {
    uint8_t *indata;
    uint32_t indata_size;
    uint8_t *outbuf;
    uint32_t outbuf_size;
    esp_jpeg_image_format_t out_format;
    esp_jpeg_image_scale_t out_scale;
} esp_jpeg_image_cfg_t;
typedef struct { uint16_t width, height; size_t output_len; } esp_jpeg_image_output_t;
esp_err_t esp_jpeg_get_image_info(esp_jpeg_image_cfg_t *cfg, esp_jpeg_image_output_t *out);
esp_err_t esp_jpeg_decode(esp_jpeg_image_cfg_t *cfg, esp_jpeg_image_output_t *out);

typedef int psa_status_t;
typedef int psa_algorithm_t;
typedef int psa_key_id_t;
typedef struct { int unused; } psa_key_attributes_t;
#define PSA_SUCCESS 0
#define PSA_KEY_ATTRIBUTES_INIT { 0 }
enum { PSA_KEY_TYPE_AES, PSA_KEY_USAGE_ENCRYPT, PSA_KEY_USAGE_DECRYPT, PSA_ALG_GCM };
#define psa_set_key_type(a, v) ((void)(a), (void)(v))
#define psa_set_key_bits psa_set_key_type
#define psa_set_key_usage_flags psa_set_key_type
#define psa_set_key_algorithm psa_set_key_type
#define psa_crypto_init() PSA_SUCCESS
#define psa_import_key(a, key, n, id) ((void)(a), (void)(key), *(id) = 1, PSA_SUCCESS)
#define psa_destroy_key(id) ((void)(id))
psa_status_t psa_generate_random(uint8_t *out, size_t n);
psa_status_t psa_aead_encrypt(psa_key_id_t id, psa_algorithm_t alg, const uint8_t *iv, size_t ivn, const uint8_t *aad, size_t aadn,
                              const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *len);
psa_status_t psa_aead_decrypt(psa_key_id_t id, psa_algorithm_t alg, const uint8_t *iv, size_t ivn, const uint8_t *aad, size_t aadn,
                              const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *len);

esp_err_t config_request_redraw(void);

#define STORAGE_DATA_DIR "sd"
void storage_lock(void);
void storage_unlock(void);
uint64_t storage_free_bytes(void);
