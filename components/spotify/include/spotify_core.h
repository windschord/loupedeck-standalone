/*
 * Pure logic of the Spotify integration (no ESP-IDF headers; only cJSON): PKCE encoding, URL building, parsing of the
 * pasted redirect URL, form encoding, action parameter validation, volume maths and Web API JSON parsing.
 * Unit tested on the host (components/spotify/test).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registered in the Spotify developer dashboard. Spotify only allows https or a loopback IP literal over http. */
#define SPOTIFY_REDIRECT_URI "http://127.0.0.1:8888/callback"
#define SPOTIFY_SCOPES "user-read-playback-state user-modify-playback-state user-read-currently-playing"
#define SPOTIFY_STEP_DEFAULT 5
#define SPOTIFY_CLIENT_ID_MAX 64
#define SPOTIFY_INPUT_MAX 1024      /* pasted redirect URL / code */
#define SPOTIFY_DEVICE_ID_MAX 64

typedef enum {
    SPOTIFY_OP_PLAY_PAUSE = 0,
    SPOTIFY_OP_PLAY,
    SPOTIFY_OP_PAUSE,
    SPOTIFY_OP_NEXT,
    SPOTIFY_OP_PREV,
    SPOTIFY_OP_VOLUME_UP,
    SPOTIFY_OP_VOLUME_DOWN,
    SPOTIFY_OP_VOLUME_SET,
    SPOTIFY_OP_SHUFFLE,
    SPOTIFY_OP_REPEAT,
    SPOTIFY_OP_COUNT,
} spotify_op_t;

typedef struct {
    spotify_op_t op;
    int step;                              /* volume_up / volume_down: 1..100 */
    int value;                             /* volume_set: 0..100 */
    char device_id[SPOTIFY_DEVICE_ID_MAX]; /* "" = the active device */
} spotify_cmd_t;

/** "play_pause" etc. -> op, or -1. */
int spotify_op_parse(const char *s);
const char *spotify_op_name(spotify_op_t op);

/** Validate {"type":"spotify","op":..., "step"?, "value"?, "device_id"?} and fill *out. false: err has the reason. */
bool spotify_cmd_from_json(const cJSON *a, spotify_cmd_t *out, char *err, size_t err_len);

int spotify_clamp_volume(int v);
/** cur + delta clamped to 0..100. */
int spotify_volume_step(int cur, int delta);
/** "off" -> "context" -> "track" -> "off" (unknown input starts at "off"). */
const char *spotify_repeat_next(const char *cur);

/* ---- PKCE / OAuth ---- */

/** base64url without padding. Returns the length written (NUL terminated) or -1 if cap is too small. */
int spotify_b64url(const uint8_t *in, size_t n, char *out, size_t cap);
/** Verifier characters are all in [A-Za-z0-9-._~] and 43..128 long. */
bool spotify_verifier_valid(const char *v);
bool spotify_client_id_valid(const char *id);
/** Percent-encode (RFC 3986 unreserved kept). Returns length or -1. */
int spotify_urlencode(const char *in, char *out, size_t cap);
/** Authorization URL for the browser. Returns length or -1. */
int spotify_build_authorize_url(const char *client_id, const char *challenge, const char *state, char *out, size_t cap);
/** application/x-www-form-urlencoded bodies for the token endpoint. Return length or -1. */
int spotify_build_token_form_code(const char *client_id, const char *code, const char *verifier, char *out, size_t cap);
int spotify_build_token_form_refresh(const char *client_id, const char *refresh_token, char *out, size_t cap);

/**
 * Accepts what the user pasted after the redirect to http://127.0.0.1:8888/callback failed to load: the whole URL,
 * just the "?code=..&state=.." query, or the bare code. Extracts and percent-decodes the code. If a state is present
 * it must equal expected_state. An "error=" parameter (user pressed "cancel") is reported. false: err has the reason.
 */
bool spotify_parse_redirect_input(const char *in, const char *expected_state, char *code, size_t code_cap,
                                  char *err, size_t err_len);

/* ---- Web API JSON ---- */

typedef struct {
    bool active;          /* a player/device exists (HTTP 200 body parsed) */
    bool is_playing;
    bool shuffle;
    int volume;           /* 0..100, -1 unknown (device without volume control) */
    char repeat[8];       /* off | context | track */
    char title[96];       /* track / episode name (UTF-8, cut at a character boundary) */
    char artist[96];      /* artists joined by ", " (show name for episodes) */
    char device[48];
} spotify_np_t;

/** Parse GET /me/player. false: not valid JSON. A body without "item" still yields active=true (e.g. between tracks). */
bool spotify_parse_player(const char *json, spotify_np_t *out);
/** Parse the token endpoint answer. refresh may come back empty (not rotated). false: no access_token. */
bool spotify_parse_token(const char *json, char *access, size_t access_cap, char *refresh, size_t refresh_cap,
                         int *expires_in);
/** Short reason from an error body: player API {"error":{"reason"|"message"}} or accounts {"error_description"|"error"}. */
void spotify_parse_api_error(const char *json, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
