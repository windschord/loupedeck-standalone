/*
 * Pure logic of the Spotify service (no ESP-IDF headers; only cJSON + svc_core): operation / dial mode tables, URI and URL
 * normalisation, volume maths, request bodies and Web API JSON parsing. Unit tested on the host (components/spotify/test).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "svc_core.h"
#include "svc_img_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registered in the Spotify developer dashboard. Spotify only allows https or a loopback IP literal over http. */
#define SPOTIFY_REDIRECT_URI "http://127.0.0.1:8888/callback"
#define SPOTIFY_SCOPES "user-read-playback-state user-modify-playback-state user-read-currently-playing playlist-read-private playlist-read-collaborative"
#define SPOTIFY_VOLUME_STEP_DEFAULT 5
#define SPOTIFY_URI_MAX 96

/* ---- tables handed to the service registry (spotify.c adds the hooks) ---- */
extern const svc_oauth_t SPOTIFY_OAUTH;
#define SPOTIFY_NOPS 15
#define SPOTIFY_NMODES 6
extern const svc_op_t SPOTIFY_OPS[SPOTIFY_NOPS];
extern const svc_mode_t SPOTIFY_MODES[SPOTIFY_NMODES];

/* ---- URI / URL ---- */
#define SPOTIFY_T_TRACK    1u
#define SPOTIFY_T_EPISODE  2u
#define SPOTIFY_T_ALBUM    4u
#define SPOTIFY_T_PLAYLIST 8u
#define SPOTIFY_T_ARTIST   16u
#define SPOTIFY_T_SHOW     32u
#define SPOTIFY_T_PLAYABLE (SPOTIFY_T_TRACK | SPOTIFY_T_EPISODE)                          /* "uris": [...] */
#define SPOTIFY_T_CONTEXT  (SPOTIFY_T_ALBUM | SPOTIFY_T_PLAYLIST | SPOTIFY_T_ARTIST | SPOTIFY_T_SHOW)   /* "context_uri" */

/**
 * Accepts "spotify:track:ID", "spotify:user:NAME:playlist:ID", "https://open.spotify.com/track/ID?si=...",
 * "https://open.spotify.com/intl-ja/album/ID", ".../embed/playlist/ID" (surrounding blanks ignored) and writes the canonical
 * "spotify:<type>:<id>" to out. Returns the SPOTIFY_T_* bit of the type, or 0 when it is not an accepted URI
 * (err: Japanese reason). allowed is a mask of SPOTIFY_T_*.
 */
unsigned spotify_normalize_uri(const char *in, unsigned allowed, char *out, size_t cap, char *err, size_t err_len);
/** svc_str_check_fn for SVC_P_URI parameters. */
bool spotify_check_playable(const char *v, char *err, size_t err_len);
bool spotify_check_context(const char *v, char *err, size_t err_len);
/** "spotify:playlist:ID" -> "ID" (false if not a playlist URI). */
bool spotify_playlist_id(const char *uri, char *id, size_t cap);

/* ---- value helpers ---- */
int spotify_clamp_volume(int v);
/** cur + delta clamped to 0..100. */
int spotify_volume_step(int cur, int delta);
/** "off" -> "context" -> "track" -> "off" (unknown input starts at "off"). */
const char *spotify_repeat_next(const char *cur);
/** progress + delta_s seconds, clamped to 0..duration (duration <= 0: only >= 0). */
int spotify_seek_target_ms(int progress_ms, int duration_ms, int delta_s);

/* ---- request bodies (returned malloc'd JSON text, NULL on failure; caller free()s) ---- */
char *spotify_body_play_uri(const char *uri);        /* {"uris":["spotify:track:.."]} */
char *spotify_body_play_context(const char *uri);    /* {"context_uri":"spotify:playlist:.."} */
char *spotify_body_transfer(const char *device_id);  /* {"device_ids":["id"],"play":true} */

/* ---- Web API JSON ---- */

#define SPOTIFY_DEVICE_NAME_MAX 128
typedef struct {
    bool active;          /* a player/device exists (HTTP 200 body parsed) */
    bool is_playing;
    bool shuffle;
    int volume;           /* 0..100, -1 unknown (device without volume control) */
    char repeat[8];       /* off | context | track */
    char title[SVC_NAME_MAX];       /* track / episode name (UTF-8, cut at a character boundary) */
    char artist[SVC_NAME_MAX];      /* artists joined by ", " (show name for episodes) */
    char device[SPOTIFY_DEVICE_NAME_MAX];
    int progress_ms;      /* -1 unknown */
    int duration_ms;      /* -1 unknown */
    char track_uri[SPOTIFY_URI_MAX];   /* spotify:track:ID / spotify:episode:ID of the item ("" unknown) */
    char context_uri[SPOTIFY_URI_MAX]; /* normalised playlist / album / artist / show URI being played ("" none, e.g. liked songs) */
    char art[SVC_IMG_URL_MAX];         /* cover art URL: smallest image >= SPOTIFY_ART_MIN_PX ("" none) */
} spotify_np_t;

#define SPOTIFY_ART_MIN_PX 90          /* a key is 90x90: the smallest cover that covers it (typically the 300px one) */

/** images: JSON array of {"url","width","height"} (Web API image objects). Picks the smallest image at least min_px wide, else the
 *  largest one; entries without a usable https URL (or one that would not fit in cap) are skipped. false when nothing usable. */
bool spotify_pick_image(const cJSON *images, int min_px, char *url, size_t cap);

/** Parse GET /me/player. false: not valid JSON. A body without "item" still yields active=true (e.g. between tracks). */
bool spotify_parse_player(const char *json, spotify_np_t *out);

#define SPOTIFY_PLAYLISTS_MAX 100   /* at most this many playlists are loaded (pages of SPOTIFY_PLAYLISTS_PAGE) */
#define SPOTIFY_PLAYLISTS_PAGE 20
#define SPOTIFY_DEVICES_MAX 10
typedef struct {
    char name[SVC_NAME_MAX];
    char uri[SPOTIFY_URI_MAX];
    char art[SVC_IMG_URL_MAX];         /* "" none */
} spotify_playlist_t;
typedef struct {
    char id[64];
    char name[SPOTIFY_DEVICE_NAME_MAX];
    bool active;
    int volume;           /* -1 unknown */
} spotify_device_t;

/** GET /me/playlists: up to max entries ({"items":[{"name","uri","images"}...]}); entries without a name or uri are skipped. -1: bad JSON. */
int spotify_parse_playlists(const char *json, spotify_playlist_t *out, int max);
/** True when a GET /me/playlists page has a further page ("next" is a non-empty string). */
bool spotify_playlists_more(const char *json);
/** GET /me/player/devices ({"devices":[...]}); restricted devices are skipped. -1: bad JSON. */
int spotify_parse_devices(const char *json, spotify_device_t *out, int max);
/** GET /playlists/{id}?fields=name -> name (false when absent). */
bool spotify_parse_name(const char *json, char *out, size_t cap);
/** Device named / identified by query: exact id, then case-insensitive exact name, then case-insensitive substring. -1: none. */
int spotify_find_device(const spotify_device_t *d, int n, const char *query);
/** Index of the active device or -1. */
int spotify_active_device(const spotify_device_t *d, int n);

/* Identity (playlist URI / device id) of the candidate each dial binding (SVC_DIAL_KEY(page, knob)) last SHOWED from a shared
 * list. The dial state machine only keeps an index and the lists are shared and re-fetched, so the index alone can point to
 * another item by the time it is applied. Entries are per binding: another page's / knob's redraw never touches them. */
typedef struct {
    bool valid;
    char id[SPOTIFY_URI_MAX];
} spotify_cand_t;
#define SPOTIFY_CAND_NONE (-2)   /* nothing recorded for the binding: the caller must abort (never fall back to the index) */
/** Record (id != NULL) or forget (NULL) the shown identity of binding key. Out-of-range keys are ignored. */
void spotify_cand_set(spotify_cand_t *tab, int nkeys, int key, const char *id);
/** Index of the recorded identity of key in the list, -1 when it is not there any more, SPOTIFY_CAND_NONE when none is recorded. */
int spotify_cand_find_playlist(const spotify_cand_t *tab, int nkeys, int key, const spotify_playlist_t *l, int n);
int spotify_cand_find_device(const spotify_cand_t *tab, int nkeys, int key, const spotify_device_t *l, int n);

#ifdef __cplusplus
}
#endif
