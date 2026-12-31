/*
 * Pure logic of what the Spotify service shows on the device (no ESP-IDF headers; unit tested on the host): automatic key icons
 * of the control ops, now-playing captions, the generated track list page (layout, paging, track JSON), request URLs / bodies of
 * the list and the now-playing poll schedule (interval, back-off, Retry-After). See docs/SPOTIFY.md.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "spotify_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- key icons */

typedef struct {
    const char *icon;                   /* name of a built-in icon (static storage) */
    int8_t state;                       /* of an op that switches something: 1 on, -1 off, 0 = nothing to tell */
    char mark[4];                       /* in the place of the dot: "1" for repeat-one, usually empty */
} spotify_icon_t;

/** Icon of the Spotify control op `op` given the last known player state (np may be NULL / !np_valid when unknown). false for ops
 *  without an icon (the key keeps its label). play_pause shows pause while playing and play otherwise; shuffle / repeat tell their state
 *  (REQ-0042). */
bool spotify_op_icon(const char *op, bool np_valid, const spotify_np_t *np, spotify_icon_t *out);
/** What an on/off key for `op` shows: 1 on, 0 off, -1 not known (no player state) or not an op that switches something. text (cap
 *  bytes) gets the mark beside it: "1" while one track is repeated, else "". */
int spotify_op_state(const char *op, bool np_valid, const spotify_np_t *np, char *text, size_t cap);
/** Change np to what `op` makes of it (play, pause, play_pause, shuffle, repeat). false: another op, or nothing plays: np stays. */
bool spotify_op_expect(const char *op, spotify_np_t *np);
/** REQ-0060: the operations that were asked for and are not over, the first one first. */
#define SPOTIFY_ASKED_MAX 20   /* more than wait in the queue of the actions */
typedef struct { struct { char op[12]; bool done; } a[SPOTIFY_ASKED_MAX]; int n; } spotify_asked_t;
/** Only operations that spotify_op_expect() knows are noted. on: asked for; else over: the first of these goes. true = noted / gone. */
bool spotify_asked(spotify_asked_t *q, const char *op, bool on);
/** Spotify carried out the first `op` that is not done: np shows it from now on, so it does not change np any more. */
void spotify_asked_done(spotify_asked_t *q, const char *op);
/** np as it will be when everything that was asked for is carried out. */
void spotify_asked_apply(const spotify_asked_t *q, spotify_np_t *np);
/** REQ-0062: only works while Spotify has a player that it controls (an "active device"). Not: choosing the player itself, and the page of a list
 *  that the key names (has_uri). */
bool spotify_op_needs_device(const char *op, bool has_uri);
/** The same for a dial. failed: after something failed; else only the modes that act on the player with every step. A list can be looked through
 *  without a player: only playing something from it needs one. */
bool spotify_mode_needs_device(const char *mode, bool failed);
/** What a key shows depends on the player state (the poll must run while such a key is displayed). */
bool spotify_op_needs_state(const char *op);
/** caption: "none" | "title" | "artist" (anything else = none). */
void spotify_np_caption(const spotify_np_t *np, bool np_valid, const char *which, char *out, size_t cap);

/* ---------------------------------------------------------------- track list page */

#define SPOTIFY_TL_PER_PAGE 11          /* keys 0..10 are tracks, key 11 is "back" */
#define SPOTIFY_TL_BACK_KEY 11

typedef struct {
    char uri[SPOTIFY_URI_MAX];
    char title[SVC_NAME_MAX];
    char artist[96];                    /* shown only until the player state is read again */
    char art[SVC_IMG_URL_MAX];          /* "" = no cover */
} spotify_track_t;

typedef enum { SPOTIFY_KEY_BLANK = 0, SPOTIFY_KEY_TRACK, SPOTIFY_KEY_BACK } spotify_key_role_t;
/** Role of a key of the generated page; for a track *track_idx is its index in the page's track array (0 .. n_on_page-1). */
spotify_key_role_t spotify_tl_key_role(int key, int n_on_page, int *track_idx);
int spotify_tl_pages(int total);                        /* >= 1 */
int spotify_tl_wrap(int page, int delta, int pages);    /* page + delta, wrapped around into 0 .. pages-1 */
int spotify_tl_offset(int page);                        /* index of the first track of a page */
void spotify_tl_page_text(int page, int pages, char *out, size_t cap);   /* "2/5" (1-based) */

typedef enum { SPOTIFY_CTX_NONE = 0, SPOTIFY_CTX_PLAYLIST, SPOTIFY_CTX_ALBUM } spotify_ctx_kind_t;
/** Kind and bare ID of a normalised context URI (spotify:playlist:ID / spotify:album:ID); NONE for anything a list cannot be built from. */
spotify_ctx_kind_t spotify_context_kind(const char *uri, char *id, size_t cap);
/** variant 0: GET /playlists/{id}/tracks, 1: GET /playlists/{id}/items (the newer name; its entries carry "item" instead of "track").
 *  Albums ignore the variant. The response is trimmed with `fields` where the endpoint supports it. false: does not fit. */
bool spotify_tracks_url(spotify_ctx_kind_t kind, const char *id, int offset, int limit, int variant, char *out, size_t cap);
bool spotify_album_art_url(const char *id, char *out, size_t cap);   /* GET /albums/{id}?fields=images(url,width) */
/** Parse a tracks page. album: simplified track objects (no cover; the caller fills `art` from the album); otherwise playlist entries
 *  ({"track"|"item": {...}}; removed / local entries are skipped). *total = the list's size when present, else -1.
 *  Returns the number of tracks stored (<= max), -1 for bad JSON. */
int spotify_parse_tracklist(const char *json, bool album, spotify_track_t *out, int max, int *total);
/** {"images":[...]} of an album -> cover URL (smallest >= SPOTIFY_ART_MIN_PX). */
bool spotify_parse_album_art(const char *json, char *url, size_t cap);
/** GET address of Spotify's oEmbed answer for a normalised URI (spotify:<type>:<id>); needs no token and also knows what the Web API does not
 *  give out (playlists made by Spotify). false: not such a URI / does not fit. */
bool spotify_oembed_url(const char *uri, char *out, size_t cap);
/** {"title":"...","thumbnail_url":"..."} of that answer; true: there is a picture. */
bool spotify_parse_oembed(const char *json, char *name, size_t name_cap, char *art, size_t art_cap);
/** Names and pictures of the playlists / albums that keys and dials are bound to (filled by the worker). */
#define SPOTIFY_COVERS_MAX 96           /* a few pages of keys and of fixed lists of dials: going back and forth must not look them up again */
#define SPOTIFY_COVER_FRESH_MS (6 * 3600 * 1000)      /* the addresses of the pictures expire within a day */
#define SPOTIFY_COVER_RETRY_MS (10 * 60 * 1000)
typedef struct {
    char uri[SPOTIFY_URI_MAX];          /* "" = free */
    char name[SVC_NAME_MAX];            /* "" = not known */
    char art[SVC_IMG_URL_MAX];          /* "" = none known */
    int64_t next_ms;                    /* look again when it is wanted after this */
    bool want;                          /* something on the screen asked for it, and it is time to look */
    bool told;                          /* spotify_cover_expired() spoke about this next_ms */
    uint32_t used;
} spotify_cover_t;
/** The entry of uri (empty name / art = not known yet; NULL: not a uri), noting that it is wanted. *ask is set when the worker has something to do. A new uri takes
 *  the place that was not used for the longest time. */
const spotify_cover_t *spotify_cover_get(spotify_cover_t *c, int n, const char *uri, int64_t now_ms, uint32_t clock, bool *ask);
/** Next one to look up (-1 = none). */
int spotify_cover_due(const spotify_cover_t *c, int n);
/** true once per entry when it is time to look again (after a failure, or before the address expires): draw the screen again, and the entries
 *  that are still on it ask for themselves. Without this a page that nothing redraws would never try again. */
bool spotify_cover_expired(spotify_cover_t *c, int n, int64_t now_ms);
/** Answer for uri: name / art "" = none / failed; what is already known stays. true = something changed. */
bool spotify_cover_set(spotify_cover_t *c, int n, const char *uri, const char *name, const char *art, int64_t now_ms);
/** Spotify asked for a pause while uri was looked up: not again before next_ms, and the others go first (one that never answers must not hold
 *  up the rest). */
void spotify_cover_put_off(spotify_cover_t *c, int n, const char *uri, int64_t next_ms);
/** REQ-0050: what a playlist knob shows while nobody chooses: the playlist that plays, else the one chosen here last, else the first of its
 *  list ("" = none for each; the result may be ""). listed: `playing` is in the list of the knob (which may hold albums and artists). */
const char *spotify_idle_list(const char *playing, bool listed, const char *chosen, const char *first);
/** {"context_uri":"...","offset":{"uri":"..."}} (malloc'd, NULL on failure). */
char *spotify_body_play_offset(const char *context_uri, const char *track_uri);

/* ---------------------------------------------------------------- songs of a playlist (REQ-0047, "song" dial mode) */

#define SPOTIFY_SONGS_MAX 200           /* at most this many songs of one list can be chosen */
#define SPOTIFY_SONGS_PAGE 20
#define SPOTIFY_SONGS_AHEAD 10          /* read on when the candidate comes this close to the end of what is loaded */
/* The list only grows while it is browsed: an index keeps meaning the same song. */
typedef struct {
    char ctx[SPOTIFY_URI_MAX];          /* the playlist / album, "" = nothing loaded */
    char name[SVC_NAME_MAX];            /* "" = unknown */
    uint32_t gen;                       /* services_link_gen() it belongs to */
    bool unavailable;                   /* Spotify does not give out the songs (a playlist made by Spotify, a private one of somebody else): it can only be played as a whole */
    bool more;                          /* the list goes on after next_offset */
    bool want;                          /* the next page is wanted now */
    int next_offset;
    int n;
    spotify_track_t *t;                 /* SPOTIFY_SONGS_MAX entries (owned by the caller) */
} spotify_songs_t;
/** Start over for another list (keeps the buffer). */
void spotify_songs_reset(spotify_songs_t *l, const char *ctx, const char *name, uint32_t gen);
/** Append a page: n usable songs of `limit` list places read at next_offset; total: length of the list (-1 unknown: read on until a page has
 *  no songs). */
void spotify_songs_add(spotify_songs_t *l, const spotify_track_t *page, int n, int limit, int total);
/** Candidates to choose from: the loaded songs, or one (the list itself) when the songs cannot be read. */
int spotify_songs_count(const spotify_songs_t *l);
/** Is this list the one of ctx (and the same link)? */
bool spotify_songs_match(const spotify_songs_t *l, const char *ctx, uint32_t gen);
int spotify_songs_find(const spotify_songs_t *l, const char *track_uri);   /* -1: not loaded */
/** Candidate idx is shown: sets and returns want. blocked: a request failed a moment ago (see spotify_retry_ms()). */
bool spotify_songs_near_end(spotify_songs_t *l, int idx, bool blocked);
/** Pause after a failed request: 3 s, after a 429 what Retry-After says (retry_after_s > 0; -1 = 429 without a usable value: 30 s), at most
 *  SPOTIFY_RETRY_AFTER_MAX_S. 0 = no 429. */
int spotify_retry_ms(int retry_after_s);
/** GET .../items answer of a list whose songs are not given out: no "items" at all. */
bool spotify_songs_missing(const char *json);

/* ---------------------------------------------------------------- now-playing poll schedule (times: monotonic ms) */

#define SPOTIFY_POLL_MS 5000            /* normal interval while something displayed needs the state */
#define SPOTIFY_POLL_IDLE_MS 30000      /* while nothing plays */
#define SPOTIFY_POLL_AWAKE_MS 15000     /* ... but not so soon after a command, or when a page with the state appears */
#define SPOTIFY_POLL_KICK_MS 700        /* after a command: Spotify answers with the old state for a moment */
#define SPOTIFY_POLL_MAX_MS 60000       /* back-off ceiling after failures */
#define SPOTIFY_RETRY_AFTER_MAX_S 86400  /* a used up quota may take hours: asking again before that only makes it worse */
typedef struct {
    int64_t last_ms;                    /* last poll (0 = never) */
    int64_t ok_ms;                      /* last poll that got an answer */
    int64_t force_ms;                   /* 0 = none; else poll at the first opportunity at/after this time */
    int64_t backoff_until_ms;           /* 429: nothing before this time */
    int64_t awake_until_ms;             /* before this time the normal interval holds although nothing plays */
    bool idle;                          /* the last answer: nothing plays (set by the poller) */
    int fails;                          /* consecutive failures */
    uint32_t kick_seq;                  /* counts spotify_poll_kick() calls */
    uint32_t seen_seq;                  /* kick_seq when the running poll began */
    bool begun;                         /* spotify_poll_begin() without spotify_poll_done() yet */
} spotify_poll_t;
/** A poll starts now: a kick that arrives while it runs is not satisfied by it (the poll may have asked before the command took
 *  effect) and survives spotify_poll_done(). */
void spotify_poll_begin(spotify_poll_t *p);
/** Should a poll run now? needed: some displayed element depends on the state. */
bool spotify_poll_due(const spotify_poll_t *p, int64_t now_ms, bool needed);
/** Record a finished poll. retry_after_s > 0 (HTTP 429) delays the next poll at least that long (capped). */
void spotify_poll_done(spotify_poll_t *p, int64_t now_ms, bool ok, int retry_after_s);
/** How long an answer may be shown as the state of the player. */
#define SPOTIFY_STATE_MAX_AGE_MS 30000
/** The last poll failed, and the last answer is too old to be shown, or will be before the next poll (back-off, a long Retry-After). */
bool spotify_poll_lost(const spotify_poll_t *p, int64_t now_ms);
/** A new account: no back-off, no failures, ask now. A poll that runs is not known any more. */
void spotify_poll_reset(spotify_poll_t *p);
/** Spotify asked for a pause (retry_after_s < 0: did not say for how long): no poll before that. Never shortens one. */
void spotify_poll_back_off(spotify_poll_t *p, int64_t now_ms, int retry_after_s);
/** Something that shows the state has just appeared: it need not wait for the long interval. */
void spotify_poll_awake(spotify_poll_t *p, int64_t now_ms);
/** A command was sent: poll again after delay_ms (earlier forces stay). */
void spotify_poll_kick(spotify_poll_t *p, int64_t now_ms, int delay_ms);
/** Milliseconds until the next poll may run (0 = now), for the poller's sleep. needed false: a long sleep. */
int spotify_poll_wait_ms(const spotify_poll_t *p, int64_t now_ms, bool needed);

#ifdef __cplusplus
}
#endif
