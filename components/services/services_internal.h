/* Shared between services.c (registry, auth, HTTP) and svc_task.c (dial runtime). */
#pragma once
#include "services.h"

/** Run one validated operation with the io lock held (wait_ms for the lock). On failure err (optional) gets the reason of THIS
 *  call, read before the lock is released. */
esp_err_t svc_run_op(const svc_service_t *s, const char *op, const cJSON *params, uint32_t wait_ms, char *err, size_t err_len);
/** Start the dial task (called by services_start()). */
esp_err_t svc_task_start(void);
/* ---- svc_cand.c: the candidates on the keys (REQ-0048) ---- */
void svc_cand_init(void);
/** Show the entries around `around` of the list that `knob` of the active page `page` is choosing from (m, cfg: as for the dial hooks), and
 *  mark `cand`. Dial task only, like svc_cand_hide(). */
void svc_cand_show(const svc_service_t *s, int page, int knob, const svc_mode_t *m, const cJSON *cfg, int around, int cand);
/** Nothing is being chosen: the keys show what is configured. */
void svc_cand_hide(void);
/** A redraw that could not be asked for yet is asked for here. true = still not: call again soon. */
bool svc_cand_retry(void);
/** The key that shows entry idx of what `knob` is choosing from was pressed (id: svc_cand_id()). Never blocks. */
void svc_task_pick(int page, int knob, int idx, uint32_t id);
/** Create the image cache lock (called by services_init(); idempotent). */
void svc_img_init(void);
/** chooser (a knob, or SVC_IMGQ_KEY(key index)) shows no candidate any more: a picture only it waits for is not fetched. */
void svc_image_chosen(int chooser);
/** Allow the image worker to be created (called by services_start(), after config_init()). */
void svc_img_start(void);
