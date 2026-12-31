/* Shared between services.c (registry, auth, HTTP) and svc_task.c (dial runtime). */
#pragma once
#include "services.h"

/** Run one validated operation with the io lock held (wait_ms for the lock). On failure err (optional) gets the reason of THIS
 *  call, read before the lock is released. */
esp_err_t svc_run_op(const svc_service_t *s, const char *op, const cJSON *params, uint32_t wait_ms, char *err, size_t err_len);
/** Start the dial task (called by services_start()). */
esp_err_t svc_task_start(void);
/** Create the image cache lock (called by services_init(); idempotent). */
void svc_img_init(void);
/** knob (> 0) does not choose any more: a picture it still waits for is not fetched. */
void svc_image_chosen(int knob);
/** Allow the image workers to be created (called by services_start(), after config_init()). */
void svc_img_start(void);
