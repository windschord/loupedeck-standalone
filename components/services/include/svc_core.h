/*
 * Pure logic of the service registry (no ESP-IDF headers; only cJSON), unit tested on the host (components/services/test):
 *  - the service / operation / dial-mode / parameter schema types and the registry,
 *  - validation of {"type":"service",...} actions and {"type":"service_dial",...} knob configs against that schema,
 *  - the JSON description served by GET /api/services (the Web UI builds its forms from it),
 *  - the dial mode state machine (rotation is coalesced or moves a candidate, press commits it or changes the mode; time is injected),
 *  - OAuth2 PKCE helpers (base64url, URL building, pasted redirect URL parsing, token JSON) and text helpers.
 * A service (components/spotify, ...) only fills in const tables + hooks; see docs/SERVICES.md.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "svc_img_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- schema */

typedef enum {
    SVC_P_INT = 0,     /* integer min..max */
    SVC_P_STRING,      /* UTF-8 text, 1..max_len bytes */
    SVC_P_ENUM,        /* one of `choices` ("a|b|c") */
    SVC_P_URI,         /* string checked by `check` (e.g. a Spotify track URI or URL) */
    SVC_P_URILIST,     /* array of 1..max_items strings, each checked by `check` */
} svc_ptype_t;

#define SVC_STR_DEFAULT_MAX 200
#define SVC_LIST_DEFAULT_MAX 8
#define SVC_SERVICE_ID_MAX 11  /* service id: NVS namespace "svc_<id>" must fit in 15 characters */
#define SVC_ENUM_VALUE_MAX 63  /* longest ENUM choice value (describe exposes it verbatim) */
#define SVC_ID_MAX 16          /* service / op / mode id: [a-z0-9_], at most this many characters */

/** Optional semantic check of a string value (return false and write a reason to err). */
typedef bool (*svc_str_check_fn)(const char *value, char *err, size_t err_len);

typedef struct {
    const char *name;            /* JSON key, [a-z0-9_] */
    const char *label;           /* Japanese label for the Web UI */
    svc_ptype_t type;
    bool required;
    int min, max, def;           /* INT: range and the value used when the parameter is absent */
    const char *choices;         /* ENUM: "a|b|c" (JSON values) */
    const char *choice_labels;   /* ENUM: "ラベルA|ラベルB|ラベルC" (same count; NULL = show the values) */
    int max_len;                 /* STRING / URI / URILIST item: bytes (0 = SVC_STR_DEFAULT_MAX) */
    int max_items;               /* URILIST (0 = SVC_LIST_DEFAULT_MAX) */
    const char *hint;            /* placeholder text, may be NULL */
    svc_str_check_fn check;      /* STRING / URI / URILIST item, may be NULL */
} svc_param_t;

/* Where an operation makes sense (bit mask, informs the Web UI; the firmware accepts any op from any input). */
#define SVC_IN_KEY         1u    /* key tap / hardware button press */
#define SVC_IN_KNOB_ROTATE 2u    /* knob cw / ccw */
#define SVC_IN_KNOB_PRESS  4u
#define SVC_IN_ANY (SVC_IN_KEY | SVC_IN_KNOB_ROTATE | SVC_IN_KNOB_PRESS)

typedef struct {
    const char *id;              /* [a-z0-9_]; ids starting with '_' are internal and never accepted from users */
    const char *label;           /* Japanese */
    uint8_t inputs;              /* SVC_IN_* */
    const svc_param_t *params;
    uint8_t nparams;
} svc_op_t;

typedef enum {
    SVC_MODE_DELTA = 0,          /* rotation ticks are summed and handed over as one net value at most every flush_ms */
    SVC_MODE_SELECT,             /* rotation browses a list locally; a press commits the candidate, flush_ms without input drops it (REQ-0046) */
} svc_mode_kind_t;

/* Two SELECT modes that belong together: the PARENT's candidate decides which list the CHILD browses (playlist -> its songs). Dials of
 * the same service on the same page are kept in step, see svc_dial_relation(). */
typedef enum { SVC_BROWSE_NONE = 0, SVC_BROWSE_PARENT, SVC_BROWSE_CHILD } svc_browse_t;

typedef struct {
    const char *id;
    const char *label;           /* Japanese; first line of the side screen */
    svc_mode_kind_t kind;
    uint16_t flush_ms;           /* DELTA: minimum interval between sends (0 = every event); SELECT: SVC_DIAL_CANCEL_MS */
    const svc_param_t *params;   /* options of this mode inside the knob config */
    uint8_t nparams;
    const char *icon;            /* side screen head line: one SVC_SYM_* (LVGL built-in symbol, UTF-8), NULL = use label */
    svc_browse_t browse;
    const char *builtin;         /* built-in icon of the side screen of a knob for which none is configured, NULL = the head line */
} svc_mode_t;

/* LVGL v9 built-in symbols (FontAwesome private-use code points, present in the built-in Montserrat 14/20/28 fonts) as UTF-8,
 * so this component needs no LVGL. Japanese words would render as tofu without a user font; symbols never do. */
#define SVC_SYM_AUDIO       "\xEF\x80\x81"   /* U+F001 */
#define SVC_SYM_LIST        "\xEF\x80\x8B"   /* U+F00B */
#define SVC_SYM_VOLUME_MAX  "\xEF\x80\xA8"   /* U+F028 */
#define SVC_SYM_PLAY        "\xEF\x81\x8B"   /* U+F04B */
#define SVC_SYM_NEXT        "\xEF\x81\x91"   /* U+F051 */
#define SVC_SYM_WARNING     "\xEF\x81\xB1"   /* U+F071 */
#define SVC_SYM_WIFI        "\xEF\x87\xAB"   /* U+F1EB */

typedef enum { SVC_AUTH_NONE = 0, SVC_AUTH_OAUTH_PKCE, SVC_AUTH_TOKEN } svc_auth_kind_t;

typedef struct {
    const char *authorize_url;   /* https://accounts.example.com/authorize */
    const char *token_url;
    const char *redirect_uri;    /* registered at the provider; https or a loopback IP literal. The user pastes the final URL. */
    const char *scopes;          /* space separated */
} svc_oauth_t;

#define SVC_NAME_MAX 304         /* a name from a service, UTF-8 with the NUL: 101 Japanese characters */
#define SVC_TEXT_MAX 400         /* a line made of names ("title - artist") */

/** What the side screen shows for a dial mode (filled by the service, formatted by the services task). */
typedef struct {
    char text[SVC_TEXT_MAX];     /* UTF-8; shown under the mode label (cut to fit, or in motion: `playing`, or while it is a candidate) */
    bool playing;                /* the text names the song of now: in motion as long as it is shown, when it does not fit */
    bool has_value;              /* also draw number + bar */
    double value, vmin, vmax;
    bool name;                   /* the text is a name (of a song, a playlist, a player): never drawn smaller, its end is cut (REQ-0056) */
    bool art;                    /* the text names something with a picture (a playlist, a song): the side screen shows both */
    char art_url[SVC_IMG_URL_MAX];   /* "" = it has none, or it is not known (yet) */
    const char *idle;            /* there is nothing to show: the label of the knob, or this short ASCII text when it has none. NULL = text */
} svc_view_t;

/** Pixel size of a key image handed to / produced by key_face hooks (Loupedeck Live keys are 90x90). */
#define SVC_FACE_W 90
#define SVC_FACE_H 90
#define SVC_FACE_PIXELS (SVC_FACE_W * SVC_FACE_H)

/** What a service wants a key to show instead of the configured label (icon / album art / caption). All optional. */
typedef struct {
    const char *icon;            /* name of a built-in icon (static storage), drawn like the icon of any other key; NULL = none */
    int8_t state;                /* with an icon, of an op that switches something: 1 on, -1 off, 0 = nothing to tell (REQ-0042) */
    char mark[4];                /* ... shown in the place of the dot, up to 2 ASCII characters; "" = the dot */
    bool has_fg;                 /* fg overrides the key's icon and label colour (icon and caption) */
    uint8_t fg[3];
    bool has_bg;                 /* bg565 overrides the key's background */
    uint16_t bg565;
    bool has_image;              /* the 90x90 RGB565 LE image buffer passed to the hook was filled */
    bool cover;                  /* the image is artwork: shown whole and smaller than the key, nothing over it, the caption below it */
    char caption[SVC_NAME_MAX];  /* one line at the bottom (ellipsis when too long); "" = none */
    bool playing;                /* the caption names the song of now: it moves when it is too long, so that all of it can be read */
    bool name;                   /* the caption is a name, see svc_view_t */
    uint32_t sig;                /* changes whenever anything above changes (redraw signature) */
} svc_face_t;

/** What the user gave a key of their own (bits, key_face()). */
#define SVC_OWN_LABEL 1u
#define SVC_OWN_ICON  2u

/** A service-generated page of keys (e.g. Spotify track list): while active, it replaces the keys of the active config page. */
typedef struct {
    bool (*active)(void);
    /** Face of key `idx` (img: SVC_FACE_PIXELS buffer). false = blank key. Never blocks on the network. */
    bool (*key)(int idx, uint16_t *img, svc_face_t *out);
    /** Key `idx` was touched: handled = true consumes it (no configured action runs). Never blocks. */
    bool (*touch)(int idx);
    /** Knob rotation while active: true = consumed. Never blocks. */
    bool (*rotate)(int delta);
    /** Leave the page (config page switched / reloaded). Never blocks. */
    void (*close)(void);
} svc_vpage_t;

/** dial_apply(): the candidate is no longer in the list. Nothing was done, and trying again cannot help. */
#define SVC_DIAL_GONE 1
typedef struct svc_service svc_service_t;
/* Hooks return 0 on success, else an esp_err_t value (ESP_ERR_NOT_FOUND etc. are only logged; the text goes through
 * svc_set_error()). All hooks except view/count/current may block on the network. */
struct svc_service {
    const char *id;              /* [a-z0-9_]{1,11}; also the NVS namespace suffix ("svc_<id>", max 15 chars) */
    const char *name;            /* Japanese display name */
    svc_auth_kind_t auth;
    const svc_oauth_t *oauth;    /* SVC_AUTH_OAUTH_PKCE */
    const char *setup_help;      /* Japanese: one paragraph shown in the 連携 tab (where to get the client id, ...) */
    const svc_op_t *ops;
    uint8_t nops;
    const svc_mode_t *modes;
    uint8_t nmodes;
    /* run one operation; the services layer holds the service's io lock and has validated the parameters */
    int (*exec)(const svc_service_t *s, const char *op, const cJSON *params);
    /* Optional: op was asked for (on), and it is over or could not be run (off). For a key: when it is pressed, although other operations may
     * come first, so that the keys can show at once what it will do. From any task, without the io lock; must not block. */
    void (*queued)(const svc_service_t *s, const char *op, bool on);
    /* dial hooks; knob = the binding key SVC_DIAL_KEY(page, hardware id 1..6) (unique per page and knob), cfg = this mode's entry of the knob config (options) */
    int (*dial_enter)(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg);
    int (*dial_step)(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg, int net);
    /* Optional: does the list of this SELECT mode have to be loaded before a new candidate is chosen (run = false: only answers, must
     * not block; > 0 = yes)? run = true: load it (may block; 0 = done, else an esp_err_t).
     * Asked again (run = false) afterwards: still wanted counts as a failure. */
    int (*dial_prepare)(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg, bool run);
    int (*dial_count)(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg);
    int (*dial_current)(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg);   /* -1 = unknown */
    int (*dial_apply)(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg, int idx);   /* 0 = done, SVC_DIAL_GONE, other = failed (may be retried) */
    /* cand: highlighted list index or -1; pending: ticks not yet sent (including the ones in flight) */
    void (*dial_view)(const svc_service_t *s, int knob, const svc_mode_t *m, const cJSON *cfg, int cand, int pending,
                      svc_view_t *out);
    /* Optional: what a key bound to `op` shows. own = SVC_OWN_*: a label or an icon of the key's own always wins over an automatic
     * icon. img: SVC_FACE_PIXELS buffer for out->has_image. Called on the UI task: must not block on the network. */
    bool (*key_face)(const svc_service_t *s, const char *op, const cJSON *action, unsigned own, uint16_t *img, svc_face_t *out);
    /* Optional: is what `op` switches on (1), off (0) or not known (-1)? text (cap bytes, "" before the call): up to 2 ASCII
     * characters shown in the place of the dot that tells on or off. Called on the UI task: must not block on the network. */
    int (*key_state)(const svc_service_t *s, const char *op, char *text, size_t cap);
    /* Optional: why can this key / this dial not do anything now (REQ-0062)? A short ASCII text, NULL = it can, or it is not known. The key and the
     * dial are shown in grey with it. failed: 0, or what the hook that has just failed returned: the reason to show instead of "ERR". Must not block on
     * the network. */
    const char *(*key_blocked)(const svc_service_t *s, const char *op, const cJSON *action);
    const char *(*dial_blocked)(const svc_service_t *s, const svc_mode_t *m, int failed);
    const svc_vpage_t *vpage;    /* optional: a generated page of keys */
};

/* ---------------------------------------------------------------- registry */

#define SVC_MAX_SERVICES 6
/** Check a definition (ids, labels, unique ops/modes, parameter schemas). false: err says what is wrong. */
bool svc_def_check(const svc_service_t *s, char *err, size_t err_len);
/** Add a (checked) service; -1 when invalid, duplicate or the table is full. */
int svc_registry_add(const svc_service_t *s, char *err, size_t err_len);
const svc_service_t *svc_find(const char *id);
int svc_count(void);
const svc_service_t *svc_at(int i);
int svc_index(const svc_service_t *s);        /* registration order, -1 if unknown */
void svc_registry_reset(void);                /* tests only */
const svc_op_t *svc_find_op(const svc_service_t *s, const char *id);
const svc_mode_t *svc_find_mode(const svc_service_t *s, const char *id);

/* ---------------------------------------------------------------- validation */

/** Check obj against a parameter schema. Keys named in skip (NULL terminated, may be NULL) are ignored; any other
 *  key not in the schema is rejected. who prefixes the error ("spotify/next"). */
bool svc_params_validate(const svc_param_t *p, size_t np, const cJSON *obj, const char *const *skip, const char *who,
                         char *err, size_t err_len);
/** Parameter value helpers (the default when absent). */
int svc_param_int(const cJSON *obj, const svc_param_t *p);
const char *svc_param_str(const cJSON *obj, const char *name);          /* NULL when absent */
const svc_param_t *svc_find_param(const svc_param_t *p, size_t np, const char *name);

/** {"type":"service","service":"spotify","op":"next", ...params}. Unknown / internal ops are refused. */
bool svc_validate_action(const cJSON *a, char *err, size_t err_len);
#define SVC_DIAL_MAX_MODES 8
/** {"type":"service_dial","service":"spotify","modes":[{"mode":"track"},{"mode":"volume","step":5}]} */
bool svc_validate_dial(const cJSON *d, char *err, size_t err_len);

/** JSON description of one service for the Web UI (ops, modes, parameter schemas; no secrets, no link status). */
cJSON *svc_describe(const svc_service_t *s);

/* ---------------------------------------------------------------- dial state machine (time injected) */

/** Key identifying one dial binding (page + knob): what the dial hooks receive as "knob". 8 knob slots per page. */
#define SVC_DIAL_KEY(page, knob) ((page) * 8 + (knob))
#define SVC_DIAL_MAX_PAGES       16   /* >= CONFIG_MAX_PAGES (checked in svc_task.c) */
#define SVC_DIAL_KEYS            SVC_DIAL_KEY(SVC_DIAL_MAX_PAGES, 0)

typedef struct {
    void *ctx;
    void (*enter)(void *ctx, int mode);                 /* the mode became current (may refresh lists, may block) */
    void (*step)(void *ctx, int mode, int net);         /* DELTA: net ticks (may block) */
    int (*count)(void *ctx, int mode);                  /* SELECT: list size */
    int (*current)(void *ctx, int mode);                /* SELECT: index of the active item or -1 */
    bool (*apply)(void *ctx, int mode, int idx);        /* SELECT: commit idx (may block). false = failed, keep the candidate so
                                                           that the next press tries again */
    void (*changed)(void *ctx);                         /* the display state changed: redraw the side screen */
    bool (*prepare)(void *ctx, int mode, bool run);     /* SELECT, may be NULL: see svc_service_t.dial_prepare */
} svc_dial_cb_t;

typedef struct {
    int n, cur;
    svc_mode_kind_t kind[SVC_DIAL_MAX_MODES];
    uint16_t flush_ms[SVC_DIAL_MAX_MODES];
    int acc, inflight;           /* DELTA: ticks waiting / being sent */
    bool has_flushed;
    uint64_t last_flush;
    int cand;                    /* SELECT: highlighted index or -1 */
    bool cand_pending;
    uint64_t shown_at;           /* SELECT: when the candidate appeared or was dropped, or loading the list ended: an earlier press is dropped */
    uint64_t cancel_at;          /* SELECT: when a candidate nobody chose is dropped */
    bool loading;                /* SELECT: prepare() is running (shown on the side screen) */
    bool prep_failed;            /* the last prepare() left no list: wait SVC_DIAL_REENTER_MS before the next one */
    bool prep_ran;               /* the last svc_dial_rotate() ran prepare() */
    uint64_t enter_at;           /* time of the last enter() (rate limit of the SELECT list reload) */
} svc_dial_t;

/** n modes in order (1..SVC_DIAL_MAX_MODES). Does not call enter(): use svc_dial_start(). */
void svc_dial_init(svc_dial_t *d, const svc_mode_t *const *modes, int n);
void svc_dial_start(svc_dial_t *d, const svc_dial_cb_t *cb, uint64_t now);
/** A SELECT list that is empty (count() <= 0: the fetch in enter() failed, e.g. network not up yet) is reloaded by
 *  re-running enter() on rotation, at most every SVC_DIAL_REENTER_MS. */
#define SVC_DIAL_REENTER_MS 3000
void svc_dial_rotate(svc_dial_t *d, const svc_dial_cb_t *cb, int delta, uint64_t now);
/** Idle time after which a candidate that was only looked at is dropped (REQ-0046; provisional value). */
#define SVC_DIAL_CANCEL_MS 5000
/** A press that ran the knob's own action reloads the SELECT list only when it is older than this. */
#define SVC_DIAL_REFRESH_MS 60000
typedef enum {
    SVC_DIAL_COMMIT = 0,         /* the candidate was applied (or no longer exists); the mode did not change */
    SVC_DIAL_COMMIT_FAILED,      /* apply() failed: the candidate is still highlighted. Call svc_dial_touch() (apply() blocked) */
    SVC_DIAL_MODE,               /* switched to the next mode */
    SVC_DIAL_IDLE,               /* a dial with one mode and nothing to commit */
} svc_dial_press_t;
/** The next press neither commits nor changes the mode (one mode, no candidate): it is free for the knob's "press" action
 *  (REQ-0049). */
bool svc_dial_press_idle(const svc_dial_t *d);
/** A candidate is highlighted: commit it and stay in the mode. Otherwise send pending ticks and switch to the next mode
 *  (cycling); with one mode this reloads it. acted: the knob's "press" action was run for this press. */
svc_dial_press_t svc_dial_press(svc_dial_t *d, const svc_dial_cb_t *cb, bool acted, uint64_t now);
/** Drop a highlighted candidate. */
void svc_dial_cancel(svc_dial_t *d, const svc_dial_cb_t *cb, uint64_t now);
/** What happens to another dial with a candidate (mode `other`) when a dial in mode `acting` was turned (or, committed, has just applied its
 *  candidate). Turning the child keeps the parent's candidate alive, turning the parent drops the child's (it is from another list), and
 *  a commit ends the whole selection. */
typedef enum { SVC_REL_NONE = 0, SVC_REL_TOUCH, SVC_REL_CANCEL } svc_dial_rel_t;
svc_dial_rel_t svc_dial_relation(const svc_mode_t *acting, const svc_mode_t *other, bool committed);
/** Restart the idle time of a highlighted candidate. This also ends svc_dial_hold(): what it was held for may be gone. */
void svc_dial_touch(svc_dial_t *d, uint64_t now);
/** The name of the candidate is long and moves across the side screen: do not drop it before `until` (svc_read_t), when all of it has been
 *  shown. Call it again before every svc_dial_tick() for as long as that name is on the screen. */
void svc_dial_hold(svc_dial_t *d, uint64_t until);
/* Which name is on its way across a side screen, and until when it has to be shown (0 = not known). The renderer tells the time a moment
 * after it took the name, so it says which one it means. */
typedef struct {
    char text[SVC_TEXT_MAX];
    uint64_t until, end;         /* end: without the limit of svc_read_start() */
} svc_read_t;
/** The side screen shows this text from now on ("" = nothing that moves). The time of the same candidate stays. */
void svc_read_show(svc_read_t *r, const char *text, bool choosing);
/** The renderer moves `text` and will have shown all of it in ms (at most SVC_DIAL_HOLD_MAX_MS count). true = `until` is new (or later: the
 *  text started over), svc_dial_hold() is wanted. */
#define SVC_DIAL_HOLD_MAX_MS 30000
bool svc_read_start(svc_read_t *r, const char *text, uint32_t ms, uint64_t now);
/** Call after svc_dial_rotate() with the time it returned (hooks may have blocked): what it chose is on the screen since then. The idle time
 *  of the candidate and the wait after a failed load start here. */
void svc_dial_shown(svc_dial_t *d, uint64_t now);
/** A press made at `at`, before what the last rotation brought up was on the screen, or before the candidate it was meant for was dropped (it
 *  waited behind a request): it must be ignored, a press acts only on what the user saw (REQ-0046). */
bool svc_dial_press_blind(const svc_dial_t *d, uint64_t at);
/** Flush what is due / drop a candidate that was not chosen in time. */
void svc_dial_tick(svc_dial_t *d, const svc_dial_cb_t *cb, uint64_t now);
/** Milliseconds until svc_dial_tick() has work to do, or -1 when idle. */
int svc_dial_wait_ms(const svc_dial_t *d, uint64_t now);

/* Input queue of the dials (the caller locks). A press is an ordering boundary: rotations are only summed with the directly
 * preceding rotation of the same page and knob; consecutive presses of one knob are merged into one counted entry. */
#define SVC_INQ_LEN 64
#define SVC_INQ_ROT_MAX 1000
typedef struct {
    int8_t page, knob;
    bool press;
    uint8_t n_press;             /* press: how many presses this entry stands for */
    int delta;
    uint64_t at;                 /* presses: time of the first one, the others came within SVC_INQ_PRESS_MERGE_MS; rotation: of the last tick */
    uint32_t gen;                /* config_generation() when it was made */
} svc_inq_evt_t;
typedef struct {
    svc_inq_evt_t e[SVC_INQ_LEN];
    int head, n;
} svc_inq_t;
#define SVC_INQ_PRESS_MERGE_MS 200
/** false only when the event could not be kept (queue full and the tail is not mergeable). */
bool svc_inq_push(svc_inq_t *q, int page, int knob, bool press, int delta, uint64_t now, uint32_t gen);
bool svc_inq_pop(svc_inq_t *q, svc_inq_evt_t *out);
/** A press that waited longer than this behind another request no longer runs the knob's own action: a light must not switch long
 *  after the press (REQ-0049). */
#define SVC_INQ_ACTION_MAX_AGE_MS 2000
bool svc_inq_action_late(const svc_inq_evt_t *e, uint64_t now);
/** A press made under another config (gen: config_generation() now) means nothing any more: the action or the modes may be others than the
 *  user saw. It still chooses the candidate that is on the screen (REQ-0046, REQ-0049). */
bool svc_inq_press_stale(const svc_inq_evt_t *e, const svc_dial_t *d, uint32_t gen);
/** Forget the presses of this knob that were made before it was turned again (later ones: svc_dial_press_blind()). Returns how many. */
int svc_inq_drop_presses(svc_inq_t *q, int page, int knob);

/* ---------------------------------------------------------------- text */

/** strlcpy that never cuts a UTF-8 sequence in half. */
void svc_utf8_copy(char *dst, size_t cap, const char *src);

#define SVC_HOST_MAX 64
/** Host (and port, if the URL names one) of an https:// URL. false: no such URL, or a host that does not fit. */
bool svc_url_host(const char *url, char *out, size_t cap);

/** Time budget of the next socket operation of a request with an overall deadline: min(per_op_ms, time left of total_ms since
 *  start_us), 0 when the deadline has passed (the caller aborts). */
int svc_time_left_ms(int64_t start_us, int64_t now_us, int total_ms, int per_op_ms);
/** A request on a connection that was kept open failed after elapsed_ms: may it be sent again on a new one? status: 0 = no answer came. Not a
 *  POST, which may have been carried out; nor a PUT with a body (play this playlist) that nobody answered in time: it would start over. */
bool svc_http_again(bool post, bool body, int status, int elapsed_ms, int timeout_ms);
/** Result of the one extra read after the body buffer filled up: 0 = the body ended exactly there (accept), 1 = more data (too
 *  large), -1 = the read failed / timed out (the response is incomplete). */
int svc_body_tail(int extra_read_result);
/** Retry-After header value: only all-digit seconds (surrounding blanks allowed) in 0..86400; anything else (HTTP-date, "30abc",
 *  out of range, NULL) is -1 = unknown. */
int svc_parse_retry_after(const char *v);
/** "Retry-After N 秒", or "待ち時間は不明" for a negative (unknown) value. */
void svc_retry_after_text(int seconds, char *out, size_t cap);
/** Refresh token record kept in NVS: "1:<client_id>:<token>". The token is bound to the client id that issued it, so after a crash
 *  between the client id and the token write a mismatching token is simply not used. unpack: false (out empty) when rec does not
 *  belong to client_id / has another format / does not fit. */
bool svc_refresh_pack(const char *client_id, const char *token, char *out, size_t cap);
bool svc_refresh_unpack(const char *rec, const char *client_id, char *out, size_t cap);
/* ---- one "finish linking" attempt (shared between the waiting Web UI handler and the actions worker) ----
 * The worker may commit (write the tokens) only while the waiter has not given up; the waiter may give up only while the worker
 * has not committed. Both decide under the same mutex, so exactly one of them wins. */
typedef enum { SVC_FIN_IDLE = 0, SVC_FIN_WAITING, SVC_FIN_DONE, SVC_FIN_ABANDONED } svc_fin_state_t;
/** Worker side: true when attempt id may commit now (it is the current attempt, still waited for, deadline not passed;
 *  deadline_us 0 = none). */
bool svc_fin_may_commit(svc_fin_state_t st, uint32_t cur_id, uint32_t id, int64_t now_us, int64_t deadline_us);
typedef enum { SVC_FIN_RES_RESULT = 0, SVC_FIN_RES_ABANDON, SVC_FIN_RES_SUPERSEDED } svc_fin_res_t;
/** Waiter side, after its wait ended (mutex held): RESULT = the worker finished, take its result; ABANDON = it has not (the
 *  waiter marks the attempt abandoned and reports the timeout); SUPERSEDED = a newer attempt replaced this one. */
svc_fin_res_t svc_fin_resolve(svc_fin_state_t st, uint32_t cur_id, uint32_t id);
/** Copy at most max_chars UTF-8 characters (and < cap bytes), appending "…" when cut. Never splits a character. */
void svc_utf8_clip(char *dst, size_t cap, const char *src, int max_chars);
/** Side screen label: mode label + "\n" + clipped text (text may be empty). */
void svc_dial_label(char *dst, size_t cap, const char *mode_label, const char *text);
/** "1:05" / "12:34" / "1:02:03" */
void svc_format_time(char *dst, size_t cap, int seconds);

/* ---------------------------------------------------------------- OAuth2 PKCE (RFC 7636) */

#define SVC_CLIENT_ID_MAX 64
#define SVC_INPUT_MAX 1024          /* pasted redirect URL / code */

int svc_b64url(const uint8_t *in, size_t n, char *out, size_t cap);
bool svc_verifier_valid(const char *v);
bool svc_client_id_valid(const char *id);
/* ---- credentials of one service as handled by the backup feature (services_export_secrets / services_import_secrets) ---- */
#define SVC_REFRESH_MAX 511          /* refresh token: 1..511 printable ASCII characters (the NVS record keeps 512 bytes incl. NUL) */
typedef struct {
    char client_id[SVC_CLIENT_ID_MAX + 1];    /* "" = not configured */
    char refresh_token[SVC_REFRESH_MAX + 1];  /* "" = not linked; needs a client id */
} svc_secrets_t;
/** Check credentials that come from outside (a backup file): client id "" or svc_client_id_valid(); the token "" or 1..SVC_REFRESH_MAX
 *  printable ASCII characters without blanks, and only together with a client id (a token belongs to the app that issued it). */
bool svc_secrets_check(const svc_secrets_t *v, char *err, size_t err_len);
int svc_urlencode(const char *in, char *out, size_t cap);
int svc_build_authorize_url(const svc_oauth_t *o, const char *client_id, const char *challenge, const char *state,
                            char *out, size_t cap);
int svc_build_token_form_code(const svc_oauth_t *o, const char *client_id, const char *code, const char *verifier,
                              char *out, size_t cap);
int svc_build_token_form_refresh(const char *client_id, const char *refresh_token, char *out, size_t cap);
/** The whole pasted URL, the "?code=..&state=.." part or the bare code. The state is required (and must match) when the input is a URL / query; a bare code is accepted (PKCE binds it). */
bool svc_parse_redirect_input(const char *in, const char *expected_state, char *code, size_t code_cap, char *err,
                              size_t err_len);
/** refresh may come back empty (not rotated). false: no access_token. */
bool svc_parse_token(const char *json, char *access, size_t access_cap, char *refresh, size_t refresh_cap,
                     int *expires_in);
/** Short reason from an error body ({"error":{"reason"|"message"}} or {"error_description"|"error"}). */
void svc_parse_api_error(const char *json, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
