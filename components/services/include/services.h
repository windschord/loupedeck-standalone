/*
 * Service registry runtime (ESP-IDF side). A "service" (Spotify, ...) is a const svc_service_t table + hooks (svc_core.h)
 * registered with services_register(). This component provides everything around it:
 *   - the generic action type {"type":"service","service":"<id>","op":"<op>", ...params} (validated against the schema),
 *   - the knob config {"type":"service_dial",...} ("dial" key of a knob): press cycles modes, rotation acts in the current
 *     mode, state is runtime only; a dedicated service task does the (blocking) work so USB callbacks never wait,
 *   - OAuth2 PKCE linking (client id + refresh token in NVS namespace "svc_<id>", never returned by any API),
 *   - HTTPS helpers with token handling (svc_api_call) and per-service locking / last-error text.
 * Threading: ops run on the actions worker (action type) or the script task (services_call); dial hooks run on the service
 * task. All of them may block ~5 s on HTTPS; never call them from the USB/event-loop task or the httpd task.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "cJSON.h"
#include "svc_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create the service task and register the "service" / "service_dial" action types. Call after actions_init() and before
 *  config_init() (the config validator must know the types). */
esp_err_t services_init(void);
bool services_available(void);
/** Register a service (call after services_init(), before config_init()). Loads its NVS state. */
esp_err_t services_register(const svc_service_t *s);

/* ---- helpers for service implementations ---- */

/** User-visible error of a service (Japanese). svc_set_error also logs it and records the reason of the operation that holds the
 *  io lock (call it only from there). */
void svc_set_error(const svc_service_t *s, const char *msg);
void svc_clear_error(const svc_service_t *s);
/** Shared "last error" for the status display only: it may belong to ANOTHER operation, so never hand it to a caller as the
 *  reason of its own call. */
void svc_last_error(const svc_service_t *s, char *out, size_t len);
/** Reason of the operation that holds the io lock (empty when it set none). Call it with the lock held, before releasing it. */
void svc_op_error(const svc_service_t *s, char *out, size_t len);

/** One request at a time per service: every network operation of a service holds this lock (one svc_api_call: up to ~15 s).
 *  On timeout ESP_ERR_TIMEOUT is returned and NO error text is stored (the caller words its own reason). */
esp_err_t svc_io_lock(const svc_service_t *s, uint32_t wait_ms);
void svc_io_unlock(const svc_service_t *s);

typedef enum { SVC_HTTP_GET = 0, SVC_HTTP_POST, SVC_HTTP_PUT } svc_http_method_t;
typedef struct {
    int status;
    char *body;        /* malloc'd, NUL terminated (may be empty) */
    size_t len;
    int retry_after;   /* seconds; -1 = absent / not a plain number of seconds (unknown) */
} svc_resp_t;
void svc_resp_free(svc_resp_t *r);
/** One HTTPS request (certificate bundle verified, 5 s per socket operation and a hard 15 s for the whole request: it runs on a helper task and returns ESP_ERR_TIMEOUT at the deadline whatever
 *  the server does; body limited to 48 KiB). bearer, ctype, body
 *  may be NULL. ESP_OK when a complete HTTP answer arrived (any status). */
esp_err_t svc_http(svc_http_method_t m, const char *url, const char *bearer, const char *ctype, const char *body, svc_resp_t *r);
/** svc_http() with the service's access token (refreshed when needed, refresh-token rotation handled) and one retry after
 *  a 401. The service's io lock must be held. ESP_OK = an HTTP answer arrived (look at r->status); otherwise an error text
 *  was set (not linked, no client id, network). */
esp_err_t svc_api_call(const svc_service_t *s, svc_http_method_t m, const char *url, const char *ctype, const char *body,
                       svc_resp_t *r);

/* ---- linking (Web UI, /api/services/<id>/auth/...) ---- */

typedef struct {
    bool linked;                                  /* a refresh token is stored (auth none: always true) */
    bool unlink_pending;                          /* unlinked in RAM (operations fail) but the NVS delete failed: retry */
    bool client_id_set;
    char client_id[SVC_CLIENT_ID_MAX + 1];        /* not a secret */
    bool auth_pending;                            /* authorization started and not yet finished */
    char last_error[256];
} svc_status_t;
void services_status(const svc_service_t *s, svc_status_t *out);
/** A different client id drops the link (the refresh token belongs to one app); both are stored in one NVS commit, so a failed
 *  save keeps the old client id and link. "" clears it. */
esp_err_t services_set_client_id(const svc_service_t *s, const char *id, char *err, size_t err_len);
esp_err_t services_auth_start(const svc_service_t *s, char *url, size_t url_len, char *err, size_t err_len);
/** Exchange the pasted redirect URL / code for tokens on the actions worker; waits at most wait_ms. */
esp_err_t services_auth_finish(const svc_service_t *s, const char *input, uint32_t wait_ms, char *err, size_t err_len);
esp_err_t services_unlink(const svc_service_t *s);
/* ---- backup of the credentials (components/backup, POST /api/backup/secrets...). Only OAuth2 services have any. ---- */
/** Copy the client id and the refresh token of s (what is in use now). ESP_ERR_INVALID_STATE for a service without credentials.
 *  Takes only the short state lock (no network). The caller must wipe *out and never log or cache it. */
esp_err_t services_export_secrets(const svc_service_t *s, svc_secrets_t *out);
/** Replace the credentials of s by *in (validated with svc_secrets_check; "" client id + "" token clears them): like a client id
 *  change it drops the current link first (cached access token, pending authorization, late token results of the old link), then
 *  stores the client id and the token (tokens written under that client id, see refresh_put). With a token the service is linked
 *  and uses it at the next call. ESP_ERR_INVALID_ARG (err = reason), ESP_ERR_INVALID_STATE (no credentials), or an NVS error:
 *  then the old state is kept when nothing was changed yet, otherwise the service is left unlinked (err says so). */
esp_err_t services_import_secrets(const svc_service_t *s, const svc_secrets_t *in, char *err, size_t err_len);
/** Changes whenever the link is dropped or the client id changes: values cached from the old link must not be reused. */
uint32_t services_link_gen(const svc_service_t *s);
/** [ {describe..., "status": {...}} ... ] for GET /api/services. No secrets. */
cJSON *services_list_json(void);

/** Run one operation synchronously on the calling task (script task): validates, takes the io lock, runs. params: object of
 *  the op's parameters (may be NULL). Returns 0 or an esp_err_t; err gets the Japanese reason. */
esp_err_t services_call(const char *service, const char *op, const cJSON *params, char *err, size_t err_len);
/** services_call() that must be over at deadline_us (absolute esp_timer time): the wait for the io lock and every request of the
 *  operation are bounded by it, and no further request is started after it passed (a caller that already reported a timeout
 *  must not see a new state change begin). A request already sent may still complete: its outcome is unknown to that caller. */
esp_err_t services_call_until(const char *service, const char *op, const cJSON *params, int64_t deadline_us, char *err, size_t err_len);

/* ---- dials (main.c event handler) ---- */

/** The knob has a "dial" on the active page: its rotation / press is handled by the service task. Never blocks. Returns false
 *  when the knob has no dial (the caller then runs the configured cw/ccw/press actions). */
bool services_dial_rotate(int knob_id, int delta);
bool services_dial_press(int knob_id);
/** Config reloaded / page switched: rebind dials and redraw their side screens. Never blocks. */
void services_dial_config_changed(void);

#ifdef __cplusplus
}
#endif
