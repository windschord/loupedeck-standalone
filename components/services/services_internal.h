/* Shared between services.c (registry, auth, HTTP) and svc_task.c (dial runtime). */
#pragma once
#include "services.h"

/** Run one validated operation with the io lock held (wait_ms for the lock). */
esp_err_t svc_run_op(const svc_service_t *s, const char *op, const cJSON *params, uint32_t wait_ms);
/** Start the dial task (called by services_init()). */
esp_err_t svc_task_start(void);
