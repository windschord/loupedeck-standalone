/*
 * Spotify Web API remote control (play/pause, next/prev, volume, shuffle/repeat, now playing).
 *
 * The device does not play audio: it controls whatever Spotify Connect device is active on the account (Premium needed).
 * Authorization Code flow with PKCE (no client secret) with the loopback redirect http://127.0.0.1:8888/callback: the user
 * logs in in a browser, the redirect fails to load, and the user pastes the resulting URL into the Web UI.
 *
 * Storage: the refresh token and the client_id live in NVS (namespace "spotify"), never in config.json and never in any
 * API answer. The access token, the PKCE verifier and the state live in RAM only.
 *
 * Threading: spotify_exec()/spotify_now_playing() block on HTTPS (~5 s per request, serialised by one mutex). Call them
 * from the actions worker (the "spotify" action type does) or from the script task; never from the USB/event loop task
 * or the httpd task. spotify_link_finish() hands the HTTPS work to the actions worker.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "spotify_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Load the stored client_id / refresh token, create the locks and register the "spotify" action type.
 *  Call after actions_init() and before config_init() (the config validator must know the type). */
esp_err_t spotify_init(void);

/** False when spotify_init() failed (the Web UI then answers 503). */
bool spotify_available(void);

typedef struct {
    bool linked;                              /* a refresh token is stored */
    bool client_id_set;
    char client_id[SPOTIFY_CLIENT_ID_MAX + 1];   /* not a secret */
    bool auth_pending;                        /* spotify_auth_start() was called and not yet finished */
    char last_error[256];                      /* last failure in Japanese ("" if none); cleared by the next success */
} spotify_status_t;
void spotify_status(spotify_status_t *out);

/** Store the client_id (NVS). A different id drops the link (the refresh token belongs to one app). "" clears it. */
esp_err_t spotify_set_client_id(const char *id, char *err, size_t err_len);
/** Create verifier/state and return the URL the user opens in a browser. Needs a client_id. */
esp_err_t spotify_auth_start(char *url, size_t url_len, char *err, size_t err_len);
/** Exchange the pasted redirect URL / code for tokens (runs on the actions worker, waits at most wait_ms). */
esp_err_t spotify_link_finish(const char *input, uint32_t wait_ms, char *err, size_t err_len);
/** Forget the refresh token and any pending authorization. */
esp_err_t spotify_unlink(void);

/** Run one command (blocking). ESP_ERR_INVALID_STATE: not linked / no client_id; ESP_ERR_NOT_FOUND: no active device. */
esp_err_t spotify_exec(const spotify_cmd_t *cmd);
/** GET /me/player. ESP_OK with np->active == false when nothing is active. */
esp_err_t spotify_now_playing(spotify_np_t *np);
/** Copy of the last error text ("" if none). */
void spotify_last_error(char *out, size_t len);

#ifdef __cplusplus
}
#endif
