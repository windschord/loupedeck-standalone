/*
 * Spotify service (Web API remote control). Registers itself with the service registry (components/services): operations for
 * keys / buttons, dial modes for knobs, OAuth linking through the common 連携 tab. The device does not play audio: it controls
 * whatever Spotify Connect device is active on the account (Premium needed).
 *
 * Redirect URI http://127.0.0.1:8888/callback (Spotify only allows https or a loopback IP): the user logs in in a browser, the
 * redirect fails to load, and the user pastes the resulting URL into the Web UI. Tokens live in NVS namespace "svc_spotify".
 */
#pragma once
#include "esp_err.h"
#include "spotify_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Register the "spotify" service. Call after services_init() and before config_init() (no task is started here; see spotify_start()). */
esp_err_t spotify_init(void);
/** Start the worker (now-playing poll, track list paging). Call after config_init() succeeded: the worker reads the config
 *  right away. Without it the service still works for plain operations; the track list refuses to open. */
esp_err_t spotify_start(void);
/** The device got its IP: poll now (the worker does not touch the network before). Safe from any task, also before spotify_start(). */
void spotify_network_ready(void);

/** GET /me/player (blocking, up to ~10 s; script task / actions worker only). ESP_OK with np->active == false when nothing is
 *  active. Used by the Berry spotify.now_playing(). err (optional) gets the reason of this call on failure. */
esp_err_t spotify_now_playing(spotify_np_t *np, char *err, size_t err_len);
/** Last error text of the service ("" if none). */
void spotify_last_error(char *out, size_t len);

#ifdef __cplusplus
}
#endif
