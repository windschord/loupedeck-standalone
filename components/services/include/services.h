/*
 * Service registry runtime (ESP-IDF side). A "service" (Spotify, ...) is a const svc_service_t table + hooks (svc_core.h)
 * registered with services_register(). This component provides everything around it:
 *   - the generic action type {"type":"service","service":"<id>","op":"<op>", ...params} (validated against the schema),
 *   - the knob config {"type":"service_dial",...} ("dial" key of a knob): rotation acts in the current mode or
 *     moves a candidate, press commits the candidate / cycles the modes / (one mode) runs the knob's "press" action; state is
 *     runtime only; a dedicated service task does the (blocking) work so USB callbacks never wait,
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
/** Start the background tasks (dial task, image fetcher). Call after config_init() succeeded: they read the config at once.
 *  Dials and cover art do nothing before this. */
esp_err_t services_start(void);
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
    int connect_ms;    /* how long connecting took; -1 = an open connection was used */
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

/** Largest body svc_http_get_limited() accepts. */
#define SVC_HTTP_LIMITED_MAX (256 * 1024)
/** GET without credentials for a binary download (cover art): same helper task, certificate bundle and hard deadline as
 *  svc_http(), but the body may be up to max_bytes (<= SVC_HTTP_LIMITED_MAX; a longer one fails with ESP_ERR_INVALID_SIZE).
 *  deadline_us: absolute esp_timer time (0 = the standard 15 s). For an API, hold the io lock of its service. */
esp_err_t svc_http_get_limited(const char *url, size_t max_bytes, int64_t deadline_us, svc_resp_t *r);

/* ---- images (cover art): fetch + JPEG decode + fit to a key + cache in PSRAM and on the SD card (REQ-0059), shared by all services ---- */

/** The picture behind `url` as a SVC_FACE_W x SVC_FACE_H RGB565 LE image: copied to out (SVC_FACE_PIXELS) and true when it is in
 *  the memory. Otherwise false, it is read from the card or fetched in the background (once; a failed URL is retried after a minute), and a
 *  redraw is requested when it arrives. Never blocks. */
bool svc_image_get(const char *url, uint16_t *out);
/** svc_image_get() for the picture of a candidate that knob (> 0) is choosing: fetched before all others that wait, once the knob rests. */
bool svc_image_get_choosing(const char *url, uint16_t *out, int knob);
/** The account behind the pictures changed: drop them, those on the card too. linked false: until the next call no picture is fetched. */
void svc_image_forget(bool linked);
/** In the memory? (no copy, no fetch) */
bool svc_image_cached(const char *url);

/* ---- keys (main.c) ---- */

/** What the service of a configured key action wants that key to show (icon / album art / caption). action: the key's action
 *  object; own: SVC_OWN_* of the key. false = draw the key as configured. img: SVC_FACE_PIXELS buffer. */
bool services_key_face(const cJSON *action, unsigned own, uint16_t *img, svc_face_t *out);
/** Scale a whole face picture (SVC_FACE_PIXELS) down to size x size with rounded corners on bg565. */
void services_fit_art(const uint16_t *face, uint16_t *out, int size, uint16_t bg565);
#define SVC_SIDE_ART 44              /* side of the square picture on a side screen */
#define SVC_SIDE_ART_PIXELS (SVC_SIDE_ART * SVC_SIDE_ART)
#define SVC_ART_RADIUS 4
/** What the service dial on knob (1..6) of the active page shows besides its text. */
typedef struct {
    bool choosing;                   /* a candidate that is not chosen yet: pressing the knob decides */
    bool art;                        /* the text belongs to a picture: leave the place for it even while it is not there yet */
    bool tag;                        /* the knob has several modes: tell with the mode's symbol which one this is */
    bool has_image;                  /* img was filled: SVC_SIDE_ART square, RGB565 LE, rounded corners on bg565 */
    uint32_t sig;                    /* changes whenever the picture does; 0 = the text has none */
} svc_side_face_t;
/** The text of the service dial on knob (1..6) of the active page: is it a name (svc_view_t.name)? run: the whole of it when it is to move if
 *  it does not fit (the song of now, a candidate), else "". candidate: it was not chosen yet. */
bool services_side_name(int knob, char *run, size_t cap, bool *candidate);
/** work: SVC_FACE_PIXELS buffer, img: SVC_SIDE_ART_PIXELS buffer. false = no service dial, or nothing but its text. Never blocks on the
 *  network. */
bool services_side_face(int knob, uint16_t bg565, uint16_t *work, uint16_t *img, svc_side_face_t *out);
/** The name of the candidate on this side screen (services_side_name()) moves and has been shown to its end in ms milliseconds: it is not dropped
 *  before (the time without input that drops a candidate is not enough to read a long name; at most 30 s). Never blocks for long. */
void services_dial_reading(int knob, const char *run, uint32_t ms);
/** State of a configured key action for an on/off key: 1 on, 0 off, -1 not known or not something a service switches. text (cap bytes)
 *  gets what to show in the place of the dot, up to 2 ASCII characters ("" = the dot). */
int services_key_state(const cJSON *action, char *text, size_t cap);
/** Why the action of this key cannot do anything now, a short ASCII text; NULL = it can, or it is not known (REQ-0062). */
const char *services_key_blocked(const cJSON *action);
/** The same for the service dial on knob (1..6) of the active page: is what its side screen shows such a reason? */
bool services_side_blocked(int knob);
/** Built-in icon (static name) for what the service dial on knob (1..6) of the active page does, to be shown when the knob has no icon of its
 *  own; NULL = none. */
const char *services_side_icon(int knob);
/** A service page of keys (Spotify track list) is shown instead of the active config page. */
bool services_vpage_active(void);
bool services_vpage_key(int idx, uint16_t *img, svc_face_t *out);
bool services_vpage_touch(int idx);       /* consumed? never blocks */
bool services_vpage_rotate(int delta);    /* consumed? never blocks */
void services_vpage_close(void);
/** Redraw the side screens of the dials of the active page (the state a dial shows changed behind its back). Never blocks. */
void services_dial_redraw(void);

/** The device has an IP (main: IP_EVENT_ETH_GOT_IP / lost IP / link down). Until it is set nothing talks to the network: dial hooks,
 *  cover art and token refresh are skipped quietly (no error, no log). Starts false. Callable from any task. */
void services_set_network_ready(bool ready);
bool services_network_ready(void);

/* ---- linking (Web UI, /api/services/<id>/auth/...) ---- */

typedef struct {
    bool linked;                                  /* a refresh token is stored (auth none: always true) */
    bool unlink_pending;                          /* unlinked in RAM (operations fail) but the NVS delete failed: retry */
    bool not_saved;                               /* linked, but only until the next restart: the newest token could not be written to NVS
                                                   * (tried again at every request) */
    bool client_id_set;
    char client_id[SVC_CLIENT_ID_MAX + 1];        /* not a secret */
    bool auth_pending;                            /* authorization started and not yet finished */
    char last_error[256];
} svc_status_t;
void services_status(const svc_service_t *s, svc_status_t *out);
/** A different client id drops the link (the refresh token belongs to one app). Not one atomic NVS commit: the old refresh
 *  record is erased first (to never resurrect an old one), then the client id is stored, each in its own commit. If the
 *  client id save fails, the old client id and link stay in RAM and the erased refresh record is written back; if that
 *  restore fails too, the refresh record is marked dirty and the next token use retries saving it (which may also fail), so a
 *  reboot before it succeeds loses the link. "" clears the client id. */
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
 *  only when the knob has no dial (the caller then runs the configured cw/ccw/press actions); true also when the input could not
 *  be queued (it is dropped: a dial replaces the legacy actions, they never run instead). */
bool services_dial_rotate(int knob_id, int delta);
bool services_dial_press(int knob_id);
/** Config reloaded / page switched: rebind dials and redraw their side screens. Never blocks. */
void services_dial_config_changed(void);

#ifdef __cplusplus
}
#endif
