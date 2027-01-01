/*
 * Loupedeck-Standalone: standalone network-attached Loupedeck Live controller.
 *
 * Wiring:  Loupedeck (USB) -> ld_* events -> actions (worker task) + script (Berry task)
 *          config/webui   -> CONFIG_EVENT  -> ui task (redraw)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nvs_keep.h"
#include "loupedeck.h"
#include "netif_eth.h"
#include "config.h"
#include "actions.h"
#include "render.h"
#include "render_text.h"
#include "script.h"
#include "pclink.h"
#include "services.h"
#include "spotify.h"
#include "webui.h"
#include "storage.h"
#include "crashlog.h"
#include "sd_wait.h"
#include "auth_screen.h"
#include "auth_service.h"
#include "esp_app_desc.h"
#include "ip_screen_ui.h"
#include "upgrade.h"

static const char *TAG = "main";

#define UI_REDRAW (1u << 0)
#define UI_MQTT   (1u << 1)
#define UI_FORCE  (1u << 2)   /* redraw every key even if unchanged (reconnect / icon or font change) */
#define UI_AUTH   (1u << 3)   /* password-reset progress overlay changed (components/auth) */

#define SD_MOUNT_TRIES 3

#define MAX_KEYS 15
static uint32_t s_sig[MAX_KEYS];  /* signature of what is currently on each key; ui task only */
static bool s_sig_valid[MAX_KEYS];
static uint32_t s_side_sig[LD_KNOB_ID_LAST + 1];   /* side screens, indexed by knob id 1..6; ui task only */
static bool s_side_valid[LD_KNOB_ID_LAST + 1];
/* Long names that move: keys, then the side screens by knob id; ui task only */
typedef struct {
    render_run_t r;               /* r.px NULL = at rest */
    int64_t t0_us;                /* when its start appeared */
    int off;                      /* what the device shows */
} run_t;
#define RUN_SIDE(id) (MAX_KEYS + (id))
#define RUNS (RUN_SIDE(LD_KNOB_ID_LAST) + 1)
static run_t s_runs[RUNS];
static bool s_run_over;           /* a name of the user's was shown to its end: draw it at rest */
static int64_t s_draw_again_us;   /* the device did not take what was drawn: draw it again at this time (0: no), nothing else may ask for it soon */
#define DRAW_AGAIN_US (500 * 1000LL)
/* When the user operates a key or knob (index as in s_runs), its own long name moves (REQ-0058). Accessed with __atomic_*: s_op_ms and s_op_held
 * are written by the event loop, s_long by the ui task. */
static uint32_t s_op_ms[RUNS];    /* the last time */
static uint32_t s_op_held;        /* bits: a finger is on the key */
static uint32_t s_long;           /* bits: the name that the user gave does not fit */
_Static_assert(RUNS <= 32, "a bit for each");
#define OP_HELD_MAX_MS 60000      /* the event for the end of a touch may get lost */
#define RUN_FRAME_MS 40           /* 2 px a step */
static bool s_draw_pending;       /* last DRAW (refresh) failed: resend even if every signature matches */
/* What the device was last told (ui task only): brightness and button colours are sent only when they change, since a
 * knob tick on a side screen redraws on every step. Forgotten on reconnect (UI_FORCE) and when a send fails. */
static int s_sent_brightness = -1;
static bool s_sent_btn_valid[LD_NUM_BUTTONS];
static uint8_t s_sent_btn[LD_NUM_BUTTONS][3];

static TaskHandle_t s_ui_task;
static TaskHandle_t s_haptic_task;

/* ld_vibrate() takes the USB tx mutex (up to 3 s while a frame upload holds it), which must not stall the event loop
 * task: the pattern is handed to a small task instead. A newer press overwrites a pending, not yet sent pattern. */
static void haptic_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t pattern = 0;
        xTaskNotifyWait(0, UINT32_MAX, &pattern, portMAX_DELAY);
        if (pattern) {
            ld_vibrate((uint8_t)pattern);
        }
    }
}

/* Feedback for a physical press (called on the press only, never on release or knob rotation). */
static void haptic_press(void)
{
    int pattern = config_haptic_pattern();
    if (pattern > 0 && s_haptic_task) {
        xTaskNotify(s_haptic_task, (uint32_t)pattern, eSetValueWithOverwrite);
    }
}

static void ui_notify(uint32_t bits)
{
    if (s_ui_task) {
        xTaskNotify(s_ui_task, bits, eSetBits);
    }
}

/* The 8 round buttons are page selectors: button i switches to page i (runtime only, like the "page" action), if that
 * page exists. NULL (nothing to do) otherwise, or when that page is already active. */
static cJSON *page_button_action(int button)
{
    if (button >= config_page_count()) {
        ESP_LOGI(TAG, "button %d: no page %d", button, button);
        return NULL;
    }
    if (button == config_active_page()) {
        ESP_LOGD(TAG, "button %d: page already active", button);
        return NULL;
    }
    cJSON *a = cJSON_CreateObject();
    if (a) {
        cJSON_AddStringToObject(a, "type", "page");
        cJSON_AddNumberToObject(a, "page", button);
    }
    return a;
}

static void run_action(cJSON *a)
{
    if (a) {
        actions_submit(a); /* takes ownership; never blocks */
    }
}

/* ------------------------------------------------------------------ event handlers (default event loop task) */

_Static_assert(IP_SCREEN_BUTTON_ID == LD_ID_BUTTON_FIRST, "the leftmost round button");
_Static_assert((int)IP_TOUCH_START == LD_TOUCH_START && (int)IP_TOUCH_MOVE == LD_TOUCH_MOVE && (int)IP_TOUCH_END == LD_TOUCH_END, "same phases");
#define SETUP_KEYS 12   /* keys 0..11 are hidden while the setup code and the address are shown */
static volatile bool s_setup_shown;     /* written by the ui task */

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* The user has just turned or pressed knob / touched key i. */
static void operated(int i, bool held)
{
    if (i < 0 || i >= RUNS) {
        return;
    }
    const uint32_t bit = 1u << i;
    __atomic_store_n(&s_op_ms[i], now_ms(), __ATOMIC_RELEASE);
    if (held) {
        __atomic_fetch_or(&s_op_held, bit, __ATOMIC_RELEASE);
    }
    if (__atomic_load_n(&s_long, __ATOMIC_ACQUIRE) & bit) {
        ui_notify(UI_REDRAW);
    }
}

/* A finger left the keys. Their names go on to their end from here (also that of a key under a second finger). */
static void released(void)
{
    const uint32_t held = __atomic_load_n(&s_op_held, __ATOMIC_ACQUIRE);
    for (int i = 0; i < MAX_KEYS; i++) {
        if (held >> i & 1 && now_ms() - s_op_ms[i] < OP_HELD_MAX_MS) {
            __atomic_store_n(&s_op_ms[i], now_ms(), __ATOMIC_RELEASE);
        }
    }
    __atomic_store_n(&s_op_held, 0, __ATOMIC_RELEASE);
}

/* Another page: what the user operated is not there any more. */
static void operated_none(void)
{
    __atomic_store_n(&s_op_held, 0, __ATOMIC_RELEASE);
    for (int i = 0; i < RUNS; i++) {
        __atomic_store_n(&s_op_ms[i], 0, __ATOMIC_RELEASE);
    }
}

/* REQ-0004: run the configured action for key / knob / button input */
static void on_ld_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    switch (id) {
    case LD_EVT_CONNECTED:
        crashlog_input("usb", 0, 1);
        ip_screen_ui_reset();
        auth_service_ld_connected(true);   /* (re)opens the 60 s window for the physical password reset */
        ui_notify(UI_REDRAW | UI_FORCE);
        break;
    case LD_EVT_DISCONNECTED:
        ESP_LOGW(TAG, "Loupedeck disconnected");
        crashlog_input("usb", 0, 0);
        released();
        auth_service_ld_connected(false);
        ip_screen_ui_reset();
        break;
    case LD_EVT_BUTTON: {
        const ld_button_evt_t *e = data;
        crashlog_input("button", e->id, e->pressed);
        /* Physical password reset (docs/AUTH.md): the reset button is swallowed during its 60 s window and while a reset is in progress. */
        if (!e->remote && auth_service_button(e->id, e->pressed)) {
            ip_screen_ui_taken(e->pressed);
            break;
        }
        if (!e->remote) {
            if (e->pressed) {
                haptic_press();
            }
            /* REQ-0036: only the device itself opens and closes the IP address screen; the API has no way to hold a button */
            if (ip_screen_ui_button(e->id, e->pressed) == IP_INPUT_SWALLOW) {
                break;
            }
        }
        if (e->pressed && e->id >= LD_ID_KNOB_FIRST && e->id <= LD_ID_KNOB_LAST) {
            operated(RUN_SIDE(e->id), false);
        }
        /* script hooks get press AND release; configured actions only fire on press. Both run. */
        /* The configured action belongs to the page that was active when the key was pressed: look it up BEFORE the script
         * hook is queued (the script task may switch the page right after and, on the other core, before this thread
         * continues). */
        cJSON *act = NULL;
        bool dial = e->pressed && e->id >= LD_ID_KNOB_FIRST && e->id <= LD_ID_KNOB_LAST && services_dial_press(e->id);   /* a dial takes the press; with one mode it runs the knob's press action itself */
        if (e->pressed && !dial) {
            if (e->id >= LD_ID_BUTTON_FIRST && e->id <= LD_ID_BUTTON_LAST) {
                act = page_button_action(e->id - LD_ID_BUTTON_FIRST);
            } else if (e->id >= LD_ID_KNOB_FIRST && e->id <= LD_ID_KNOB_LAST) {
                act = config_dup_knob_action(-1, e->id, CONFIG_KNOB_PRESS);
            }
        }
        if (e->id >= LD_ID_BUTTON_FIRST && e->id <= LD_ID_BUTTON_LAST) {
            script_on_button(e->id - LD_ID_BUTTON_FIRST, e->pressed);
        } else if (e->id >= LD_ID_KNOB_FIRST && e->id <= LD_ID_KNOB_LAST) {
            script_on_knob_press(e->id, e->pressed);
        }
        run_action(act);
        break;
    }
    case LD_EVT_KNOB: {
        const ld_knob_evt_t *e = data;
        crashlog_input("knob", e->id, e->delta);
        if (ip_screen_ui_rotate() == IP_INPUT_SWALLOW) {
            break;
        }
        operated(RUN_SIDE(e->id), false);
        bool paged = services_vpage_rotate(e->delta);   /* a generated page (Spotify track list) takes the rotation to turn its pages */
        /* cw/ccw run once per detent step by default (knob "repeat": "step"), or once per event ("once"); capped */
        cJSON *acts[CONFIG_KNOB_REPEAT_MAX];   /* looked up before the script hook is queued (see LD_EVT_BUTTON) */
        /* repeat count and actions come from one config snapshot (a page switch / config replace can't mix them) */
        int n = 0;
        if (!paged && !services_dial_rotate(e->id, e->delta)) {   /* a service dial (knob "dial") takes the rotation itself */
            n = config_dup_knob_turn(-1, e->id, e->delta, e->delta > 0 ? CONFIG_KNOB_CW : CONFIG_KNOB_CCW, acts, CONFIG_KNOB_REPEAT_MAX);
        }
        script_on_knob(e->id, e->delta);
        for (int i = 0; i < n; i++) {
            run_action(acts[i]);
        }
        break;
    }
    case LD_EVT_TOUCH: {
        const ld_touch_evt_t *e = data;
        if (e->phase != LD_TOUCH_MOVE) {
            crashlog_input("touch", e->key, e->phase);
        }
        if (!e->remote) {
            const bool covered = s_setup_shown && e->key >= 0 && e->key < SETUP_KEYS;
            if (ip_screen_ui_touch(e->touch_id, (ip_touch_t)e->phase, covered) == IP_INPUT_SWALLOW) {
                break;
            }
        }
        /* a generated page of keys (Spotify track list) consumes the touch: the configured key underneath must not fire */
        bool consumed = e->phase == LD_TOUCH_START && e->key >= 0 && services_vpage_touch(e->key);
        if (e->phase == LD_TOUCH_END) {
            released();
        } else if (e->phase == LD_TOUCH_START && e->key < MAX_KEYS && !consumed) {
            operated(e->key, !e->remote);   /* the end of a touch of the API may never come */
        }
        cJSON *act = (e->phase == LD_TOUCH_START && e->key >= 0 && !consumed) ? config_dup_key_action(-1, e->key) : NULL;
        if (e->phase == LD_TOUCH_START && e->key >= 0 && !e->remote) {
            haptic_press();   /* key taps only; touches outside the key grid are not presses */
        }
        script_on_touch(e->key, e->phase);
        run_action(act);
        break;
    }
    default:
        break;
    }
}

/* The page last reported to the script (event loop task only). */
static int s_notified_page = -1;
static char s_notified_name[48];

static void on_config_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    if ((id == CONFIG_EVT_PAGE_CHANGED && data) || id == CONFIG_EVT_RELOADED) {
        /* on_page(name, index): both from one config snapshot (a replaced config can change the pages between the page
         * switch and this handler). A page switch always notifies; a config replacement only when it moved the active
         * page (or renamed it). */
        char name[48];
        int idx = config_active_page_info(name, sizeof(name));
        crashlog_page(idx);
        if (id == CONFIG_EVT_PAGE_CHANGED || idx != s_notified_page || strcmp(name, s_notified_name) != 0) {
            script_on_page(name, idx);
        }
        s_notified_page = idx;
        strlcpy(s_notified_name, name, sizeof(s_notified_name));
    }
    if (id == CONFIG_EVT_RELOADED || (id == CONFIG_EVT_PAGE_CHANGED && data)) {
        services_vpage_close();   /* a generated page (track list) belongs to the page it was opened on */
        operated_none();
    }
    if (id == CONFIG_EVT_RELOADED || id == CONFIG_EVT_OVERLAY_CLEARED || (id == CONFIG_EVT_PAGE_CHANGED && data)) {
        services_dial_config_changed();   /* rebind dials / redraw their side screens (the service task does the work) */
    }
    ui_notify(id == CONFIG_EVT_RELOADED ? (UI_REDRAW | UI_MQTT) : UI_REDRAW);
}

static void on_mqtt_value(void)
{
    ui_notify(UI_REDRAW);
}

static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)data;
    if (id == IP_EVENT_ETH_LOST_IP) {
        services_set_network_ready(false);
        return;
    }
    services_set_network_ready(true);   /* services / Spotify / cover art stay off the network until now */
    spotify_network_ready();
    ui_notify(UI_MQTT);
    services_dial_config_changed();   /* a dial bound before the network was up shows a connect error: rebind now that we have an IP */
}

/* ------------------------------------------------------------------ ui task: all blocking USB drawing happens here */

static uint16_t *pc_scratch;   /* ui task only */
static uint16_t *s_art;        /* ui task only: artwork at the size it is drawn */
#define ART_PIXELS (RENDER_KEY_ART_MAX * RENDER_KEY_ART_MAX)
_Static_assert(ART_PIXELS >= SVC_SIDE_ART_PIXELS, "one buffer for both");
_Static_assert(SVC_SIDE_ART == RENDER_SIDE_ART, "the services fit the picture to what the renderer draws");

static bool setup_pending(void)
{
    auth_reset_view_t v;
    auth_service_reset_view(&v);
    return v.setup_active || v.setup_locked;
}

static bool s_auth_overlay;   /* see draw_auth_overlay(); ui task only */

static void draw_again(void)
{
    s_draw_again_us = esp_timer_get_time() + DRAW_AGAIN_US;
}

static int run_offset(const run_t *o)
{
    return rt_run_offset((uint32_t)((esp_timer_get_time() - o->t0_us) / 1000), o->r.len - o->r.w);
}

static void run_stop(int i)
{
    render_run_free(&s_runs[i].r);
}

/* Surface i was drawn anew into buf (width px wide), with the start of the text of r (NULL px: at rest). The same text as before (its picture
 * came in, say) goes on where it was. quick: the user made it appear, so it moves on soon. Takes over r. When buf does not reach the device:
 * run_stop(), or it would move over the old picture. */
static void run_start(int i, const render_run_t *r, bool quick, uint16_t *buf, int width)
{
    run_t *o = &s_runs[i];
    const bool same = o->r.px && r->px && o->r.id == r->id;
    run_stop(i);
    o->r = *r;
    o->off = 0;
    if (same) {
        o->off = run_offset(o);
        render_run_copy(&o->r, o->off, buf + (size_t)o->r.y * width + o->r.x, width);
    } else {
        o->t0_us = esp_timer_get_time() - rt_run_ahead(quick, r->len - r->w) * 1000LL;
    }
}

/* What is left of the first time that all of the text of surface i is shown; 0 = it was, or it does not move. */
static uint32_t run_first_ms(int i)
{
    const run_t *o = &s_runs[i];
    const int64_t gone = (esp_timer_get_time() - o->t0_us) / 1000, all = o->r.px ? rt_run_ms(o->r.len - o->r.w) : 0;
    return gone < all ? (uint32_t)(all - gone) : 0;
}

/* Does the user operate key / knob i, or did they, and its name has not been shown to its end since? */
static bool in_use(int i)
{
    const uint32_t at = __atomic_load_n(&s_op_ms[i], __ATOMIC_ACQUIRE), ago = now_ms() - at;
    if (__atomic_load_n(&s_op_held, __ATOMIC_ACQUIRE) >> i & 1 && ago < OP_HELD_MAX_MS) {
        return true;
    }
    if (at && ago < RT_RUN_HOLD_MS) {
        return true;
    }
    const run_t *o = &s_runs[i];
    if (!at || !o->r.px || !o->r.own) {
        return false;
    }
    const uint32_t ms = (uint32_t)((esp_timer_get_time() - o->t0_us) / 1000);
    return !rt_run_ended(ms, ago < ms ? ms - ago : 0, o->r.len - o->r.w);
}

/* What tells whether surface i has to be drawn: its signature, and whether its name moves. */
static uint32_t run_sig(uint32_t sig, int i, bool touched)
{
    return touched && s_long >> i & 1 ? sig * 16777619u ^ 1u : sig;
}

static void run_long(int i, const render_run_t *r)
{
    if (r->own || r->cut) {
        __atomic_fetch_or(&s_long, 1u << i, __ATOMIC_RELEASE);
    } else {
        __atomic_fetch_and(&s_long, ~(1u << i), __ATOMIC_RELEASE);
    }
}

/* A candidate stays until its name was shown to its end. */
static void tell_reading(uint8_t id, const config_knob_disp_t *d)
{
    const uint32_t ms = d->run ? run_first_ms(RUN_SIDE(id)) : 0;
    if (ms) {
        services_dial_reading(id, d->run, ms);
    }
}

/* Move every long name to where it is now. Only the line with the text is sent (about a seventh of a key). Returns the ms until the next step, or -1
 * when nothing moves. At least half of the time the link to the device is left to everything else. */
static int run_step(uint16_t *buf)
{
    bool any = false;
    for (int i = 0; i < RUNS; i++) {
        any = any || s_runs[i].r.px;
    }
    if (!any) {
        return -1;
    }
    if (s_auth_overlay || !ld_is_connected()) {   /* its keys lie over them; a new connection draws everything again */
        return 500;
    }
    for (int i = 0; i < RUNS; i++) {
        if (s_runs[i].r.px && s_runs[i].r.own && !in_use(i)) {
            run_stop(i);
            *(i < MAX_KEYS ? &s_sig_valid[i] : &s_side_valid[i - MAX_KEYS]) = false;
            s_run_over = true;
        }
    }
    if (s_run_over) {
        return 0;
    }
    const int64_t t = esp_timer_get_time();
    bool sent = false, failed = false;
    for (int i = 0; i < RUNS; i++) {
        run_t *o = &s_runs[i];
        const int off = o->r.px ? run_offset(o) : o->off;
        if (off == o->off) {
            continue;
        }
        render_run_copy(&o->r, off, buf, o->r.w);
        const uint16_t x = (uint16_t)o->r.x, y = (uint16_t)o->r.y, w = (uint16_t)o->r.w, h = (uint16_t)o->r.h;
        if ((i < MAX_KEYS ? ld_draw_key_part((uint8_t)i, x, y, w, h, buf) : ld_draw_side_part((uint8_t)(i - MAX_KEYS), x, y, w, h, buf)) != ESP_OK) {
            ESP_LOGW(TAG, "text of surface %d not sent", i);
            failed = true;   /* the others may do better, and what was sent has to appear */
            continue;
        }
        o->off = off;
        sent = true;
    }
    if (sent) {
        s_draw_pending = ld_refresh() != ESP_OK;
        if (s_draw_pending) {
            draw_again();
        }
    }
    if (failed) {
        return 500;
    }
    const int busy = (int)((esp_timer_get_time() - t) / 1000);
    return busy * 2 > RUN_FRAME_MS ? busy : RUN_FRAME_MS - busy;
}

/* REQ-0065: the knob shows a value that arrives by MQTT, while it is known */
static bool show_mqtt_value(int knob_id, config_knob_disp_t *d)
{
    config_knob_source_t src;
    double v;
    if (!config_get_knob_source(-1, knob_id, &src) || !actions_mqtt_value(src.topic, src.field, &v)) {
        return false;
    }
    config_knob_source_show(&src, v, d);
    return true;
}

/* REQ-0012: redraw only the keys that changed */
static void redraw_all(uint16_t *buf, uint16_t *img, bool force)
{
    ld_info_t info;
    if (ld_get_info(&info) != ESP_OK) {
        return;
    }
    if (force) {
        s_sent_brightness = -1;
        memset(s_sent_btn_valid, 0, sizeof(s_sent_btn_valid));
        for (int i = 0; i < RUNS; i++) {
            run_stop(i);   /* also of a side screen that this device does not have */
        }
        memset(s_sig_valid, 0, sizeof(s_sig_valid));   /* what does not get to the device now is drawn next time */
        memset(s_side_valid, 0, sizeof(s_side_valid));
    }
    ip_view_t ip;
    ip_screen_ui_view(setup_pending(), &ip);
    ip_cell_t probe;
    s_setup_shown = ip.setup && ip_view_cell(&ip, 0, info.key_cols, info.key_rows, &probe);     /* a smaller grid shows nothing */
    int bright = config_brightness();
    if (bright == 0 && (ip.open || ip.setup)) {
        bright = 6;     /* the default: the address must be readable whatever is configured */
    }
    if (bright != s_sent_brightness) {
        s_sent_brightness = ld_set_brightness((uint8_t)bright) == ESP_OK ? bright : -1;
    }
    uint8_t leds[CONFIG_BUTTON_COUNT][3];
    config_get_button_leds(leds);   /* page colours (active page full, others dimmed, no page = off) + script overlays */
    for (uint8_t i = 0; i < LD_NUM_BUTTONS && i < CONFIG_BUTTON_COUNT; i++) {
        const uint8_t *c = leds[i];
        if (s_sent_btn_valid[i] && !memcmp(s_sent_btn[i], c, 3)) {
            continue;
        }
        s_sent_btn_valid[i] = ld_set_button_color(i, c[0], c[1], c[2]) == ESP_OK;
        memcpy(s_sent_btn[i], c, 3);
    }
    int nkeys = info.key_cols * info.key_rows;
    if (nkeys > MAX_KEYS) {
        nkeys = MAX_KEYS;
    }
    int drawn = 0;
    const bool vpage = services_vpage_active();   /* a service page (Spotify track list) replaces the keys of the config page */
    for (int i = 0; i < nkeys; i++) {
        config_key_t k;
        svc_face_t f = { 0 };
        ip_cell_t cell;
        bool has_face = false;
        if (ip_view_cell(&ip, i, info.key_cols, info.key_rows, &cell)) {
            config_key_text(&k, cell.text, cell.large ? CONFIG_LABEL_LARGE : CONFIG_LABEL_SMALL, cell.bg565);
            k.notice = true;
            if (cell.bits) {
                ip_cell_draw(&cell, img);
                has_face = f.has_image = true;
                f.sig = cell.sig;
            }
        } else if (vpage) {
            config_key_text(&k, "", CONFIG_LABEL_SMALL, 0);   /* white, what the page draws, too */
            has_face = services_vpage_key(i, img, &f);
            k.present = has_face;   /* no face = a blank (black) key */
        } else {
            config_get_key(-1, i, &k);
            char label[sizeof(k.label)];
            strlcpy(label, k.label, sizeof(label));
            pclink_apply_key(i, &k, pc_scratch);   /* PC agent override / offline marker (RAM only) */
            if (k.present) {
                const unsigned own = (k.label[0] ? SVC_OWN_LABEL : 0) | (k.icon[0] ? SVC_OWN_ICON : 0);
                /* a service may draw the key itself: cover art, an icon for a control op (never over an explicit label / icon, nor over a picture from the PC) */
                cJSON *act = config_dup_key_action(-1, i);
                if (act && k.state == CONFIG_STATE_UNKNOWN) {   /* REQ-0042: no script told the state */
                    char text[sizeof(k.state_text)];
                    const int on = services_key_state(act, text, sizeof(text));
                    if (on >= 0) {
                        k.state = on ? CONFIG_STATE_ON : CONFIG_STATE_OFF;
                        strlcpy(k.state_text, text, sizeof(k.state_text));
                    }
                }
                has_face = act && !k.image565 && services_key_face(act, own, img, &f);
                const char *why = act && !k.image565 && !strcmp(label, k.label) ? services_key_blocked(act) : NULL;   /* not over what the PC shows */
                if (why) {   /* REQ-0062: the icon still tells which key it is */
                    k.dimmed = k.notice = true;
                    k.state = k.state == CONFIG_STATE_NONE ? CONFIG_STATE_NONE : CONFIG_STATE_UNKNOWN;
                    f.state = 0;
                    strlcpy(k.label, why, sizeof(k.label));
                }
                cJSON_Delete(act);
            }
        }
        render_face_t rf = { 0 };
        if (has_face) {
            rf.art = f.cover;
            rf.image = !f.has_image ? NULL : f.cover ? s_art : img;
            rf.icon = f.icon;
            rf.state = f.state > 0 ? CONFIG_STATE_ON : f.state < 0 ? CONFIG_STATE_OFF : CONFIG_STATE_NONE;
            strlcpy(rf.mark, f.mark, sizeof(rf.mark));
            rf.has_fg = f.has_fg;
            memcpy(rf.fg, f.fg, sizeof(rf.fg));
            rf.has_bg = f.has_bg;
            rf.bg565 = f.bg565;
            rf.caption = f.caption[0] ? f.caption : NULL;
            rf.run = f.playing;
            rf.name = f.name;
            rf.sig = f.sig;
        }
        const uint32_t sig = has_face ? render_key_face_sig(&k, &rf) : render_key_sig(&k);
        const bool touched = in_use(i);
        if (!force && s_sig_valid[i] && s_sig[i] == run_sig(sig, i, touched)) {
            continue; /* unchanged: skip LVGL render and USB transfer */
        }
        if (rf.art && rf.image) {
            services_fit_art(img, s_art, render_face_art_size(&k, &rf), rf.has_bg ? rf.bg565 : k.bg565);
        }
        render_run_t run = { .touched = touched };
        if ((has_face ? render_key_face(&k, &rf, buf, &run) : render_key(&k, buf, &run)) != ESP_OK) {
            ESP_LOGW(TAG, "render key %d failed", i);
            continue;
        }
        run_long(i, &run);
        s_sig_valid[i] = false; /* only trusted once the device accepted the frame */
        run_start(i, &run, touched, buf, LD_KEY_SIZE);
        if (ld_draw_key_ex((uint8_t)i, buf, false) != ESP_OK) {
            ESP_LOGW(TAG, "draw key %d failed", i);
            draw_again();
            run_stop(i);
            memset(s_sig_valid, 0, sizeof(s_sig_valid)); /* unknown device state: redraw everything next time */
            return;
        }
        s_sig[i] = run_sig(sig, i, touched);
        s_sig_valid[i] = true;
        drawn++;
    }
    if (ld_has_side_screens()) {
        /* side screens next to the knobs (60x90, id 1..6): same signature scheme; the active page's config + overlays */
        for (uint8_t id = LD_KNOB_ID_FIRST; id <= LD_KNOB_ID_LAST; id++) {
            config_knob_disp_t d;
            config_get_knob_display(-1, id, &d);
            char own[sizeof(d.label)];
            strlcpy(own, d.label, sizeof(own));
            d.row = (uint8_t)((id - LD_KNOB_ID_FIRST) % 3);
            /* a value or a text of the user's script stays */
            const bool from_mqtt = !d.has_value && !strcmp(d.label, d.base_label) && show_mqtt_value(id, &d);
            pclink_apply_side(id, &d, pc_scratch);
            if (from_mqtt && (d.image565 || strcmp(own, d.label))) {
                d.has_value = false;    /* what the PC shows here is not hidden behind the number */
            }
            static char run_text[SVC_TEXT_MAX];
            bool candidate = false;   /* also beside a picture of the user's, where d.choosing is not set */
            if (!strcmp(own, d.label)) {
                d.name = services_side_name(id, run_text, sizeof(run_text), &candidate);
                d.run = run_text[0] ? run_text : NULL;
                if (services_side_blocked(id)) {   /* REQ-0062 */
                    d.dimmed = d.notice = true;
                }
            }
            const char *mode_icon;   /* not over the label of a script */
            if (!d.icon[0] && rt_is_symbol_line(d.label) && !d.image565 && !strcmp(own, d.label) && (mode_icon = services_side_icon(id))) {   /* REQ-0063: like a knob with an icon */
                snprintf(d.icon, sizeof(d.icon), "builtin:%s", mode_icon);
            }
            svc_side_face_t sf;
            const bool builtin = config_icon_builtin(d.icon) != NULL;
            /* not under what the PC shows or a picture of the user's */
            if (!d.image565 && !strcmp(own, d.label) && (!d.icon[0] || builtin) && services_side_face(id, d.bg565, img, s_art, &sf)) {
                d.choosing = sf.choosing;
                d.art = sf.art && (sf.sig || !builtin);   /* nothing to show: the icon stays */
                d.art_tag = sf.tag;
                d.art565 = sf.has_image ? s_art : NULL;
                d.art_gen = sf.sig;
            }
            const uint32_t sig = render_side_sig(&d);
            const bool touched = in_use(RUN_SIDE(id));
            if (!force && s_side_valid[id] && s_side_sig[id] == run_sig(sig, RUN_SIDE(id), touched)) {
                tell_reading(id, &d);   /* turned away and back before this task saw it */
                continue;
            }
            render_run_t run = { .touched = touched };
            if (render_side(&d, buf, &run) != ESP_OK) {
                ESP_LOGW(TAG, "render side %d failed", id);
                continue;
            }
            run_long(RUN_SIDE(id), &run);
            s_side_valid[id] = false;
            run_start(RUN_SIDE(id), &run, touched || candidate, buf, LD_SIDE_W);
            if (ld_draw_side_ex(id, buf, false) != ESP_OK) {
                ESP_LOGW(TAG, "draw side %d failed", id);
                draw_again();
                run_stop(RUN_SIDE(id));
                memset(s_sig_valid, 0, sizeof(s_sig_valid));
                memset(s_side_valid, 0, sizeof(s_side_valid));
                return;
            }
            s_side_sig[id] = run_sig(sig, RUN_SIDE(id), touched);
            s_side_valid[id] = true;
            tell_reading(id, &d);
            drawn++;
        }
    }
    if (drawn == 0 && !s_draw_pending) {
        return;
    }
    /* VERIFY: a single DRAW after many FRAMEBUFF writes (upstream refreshes per write) */
    s_draw_pending = ld_refresh() != ESP_OK;
    if (s_draw_pending) {
        draw_again();
        ESP_LOGW(TAG, "refresh failed; will resend DRAW on next redraw");
    }
}

/* ---- auth overlay: 4 keys of the middle row show the password-reset progress, or the one-time setup code while no
 * password is set (ASCII only: no custom font needed) ---- */

static void auth_ui_notify(void)
{
    ui_notify(UI_AUTH);
}

static void overlay_key(uint16_t *buf, int idx, const char *label, uint16_t bg565, uint8_t size)
{
    config_key_t k;
    config_key_text(&k, label, size, bg565);
    k.notice = true;
    if (render_key(&k, buf, NULL) == ESP_OK) {
        ld_draw_key_ex((uint8_t)idx, buf, false);
    }
}

static void draw_auth_overlay(uint16_t *buf, uint16_t *img)
{
    ld_info_t info;
    if (ld_get_info(&info) != ESP_OK) {
        return;
    }
    auth_reset_view_t v;
    auth_screen_t scr;
    auth_service_reset_view(&v);
    if (!auth_screen(&v, &scr)) {
        if (s_auth_overlay) {   /* overlay just ended: restore the configured keys */
            s_auth_overlay = false;
            redraw_all(buf, img, true);
        }
        return;
    }
    if (info.key_cols * info.key_rows < 8) {
        return;
    }
    s_auth_overlay = true;
    static const uint16_t bg[] = { [AUTH_SCREEN_PROGRESS] = 0xFC00 /* orange */, [AUTH_SCREEN_ALERT] = 0xC000 /* red */,
                                   [AUTH_SCREEN_SETUP] = 0x001F /* blue */, [AUTH_SCREEN_DONE] = 0x0400 /* green */ };
    for (int i = 0; i < 4; i++) {
        overlay_key(buf, 4 + i, scr.label[i], bg[scr.kind], i == scr.large ? CONFIG_LABEL_MEDIUM : CONFIG_LABEL_SMALL);
    }
    ld_refresh();
}

static void ip_ui_notify(void)
{
    ui_notify(UI_REDRAW);
}

static void ui_task(void *arg)
{
    (void)arg;
    uint16_t *buf = heap_caps_malloc(RENDER_KEY_PIXELS * sizeof(uint16_t), MALLOC_CAP_8BIT);
    uint16_t *img = heap_caps_malloc(SVC_FACE_PIXELS * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);   /* cover art of one key at a time */
    s_art = heap_caps_malloc(ART_PIXELS * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf || !img || !s_art) {
        ESP_LOGE(TAG, "no memory for key buffers");
        vTaskDelete(NULL);
    }
    /* PC agent overlay image, copied per render. Optional: without it only the PC overlay IMAGES are off (pclink_apply_* get NULL
     * and never copy one; labels / colours still apply), the UI task must keep running for the setup code / reset screens. */
    pc_scratch = heap_caps_malloc(PCLINK_IMG_BYTES_MAX, MALLOC_CAP_8BIT);
    if (!pc_scratch) {
        ESP_LOGW(TAG, "no memory for the PC overlay image buffer: PC images disabled");
    }
    int wait = -1;
    for (;;) {
        uint32_t bits = 0;
        xTaskNotifyWait(0, UINT32_MAX, &bits, wait < 0 ? portMAX_DELAY : pdMS_TO_TICKS(wait));
        if (s_run_over) {
            s_run_over = false;
            bits |= UI_REDRAW;
        }
        if (s_draw_again_us && esp_timer_get_time() >= s_draw_again_us) {
            s_draw_again_us = 0;
            bits |= UI_REDRAW;
        }
        if (bits & UI_MQTT) {
            char uri[128];
            config_mqtt_uri(uri, sizeof(uri));
            if (actions_mqtt_watch_config() != ESP_OK) {
                ESP_LOGE(TAG, "no memory for the MQTT values");
            }
            actions_mqtt_set_uri(uri);
        }
        if ((bits & UI_AUTH) && setup_pending() != s_setup_shown) {
            bits |= UI_REDRAW;      /* the rows around the setup code appear or go */
        }
        if (bits & UI_REDRAW) {
            redraw_all(buf, img, bits & UI_FORCE);
        }
        if (bits & (UI_REDRAW | UI_AUTH)) {
            draw_auth_overlay(buf, img);
        }
        wait = run_step(buf);
        if (!ld_is_connected()) {
            s_draw_again_us = 0;   /* a new connection draws everything */
        } else if (s_draw_again_us) {
            const int64_t left = (s_draw_again_us - esp_timer_get_time()) / 1000 + 1;
            const int ms = left > 0 ? (int)left : 0;
            wait = wait >= 0 && wait < ms ? wait : ms;
        }
    }
}

/* REQ-0051. Never returns. */
static void stop_old_firmware(const char *why)
{
    esp_err_t err = ld_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "loupedeck: %s", esp_err_to_name(err));
    }
    old_firmware_wait(why);
}

void app_main(void)
{
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    nvs_keep_result_t kept;     /* logged there */
    esp_err_t err = nvs_keep_init(&kept);   /* NVS without a free page is repaired, or only read: nothing is ever erased (REQ-0037) */
    char why[96];
    if (err == ESP_ERR_NVS_NEW_VERSION_FOUND) {     /* the password, API tokens and links are in there: leave them alone */
        stop_old_firmware("the internal flash (NVS) was written in a newer format");
    }
    ESP_ERROR_CHECK(err);
    char newest[32];
    if (upgrade_is_downgrade(esp_app_get_description()->version, newest, sizeof(newest))) {
        snprintf(why, sizeof(why), "%s, but %s already ran here", esp_app_get_description()->version, newest);
        stop_old_firmware(why);
    }
    crashlog_boot();    /* first: how did the previous run end? */
    /* Start the lwIP tcpip thread before anything can open a socket: once Spotify is linked, services_init()/the dial task
     * may refresh a token or fetch a list right away, and an lwIP call before esp_netif_init() asserts ("Invalid mbox").
     * netif_eth_start() calls it again later, which is a no-op once it is initialized. */
    ESP_ERROR_CHECK(esp_netif_init());

    /* REQ-0022: nothing else starts without the card */
    esp_err_t sd_err = ESP_OK;
    storage_state_t sd = storage_mount(&sd_err);
    for (int i = 1; i < SD_MOUNT_TRIES && sd != STORAGE_READY; i++) {
        ESP_LOGW(TAG, "SD card: %s; retrying", esp_err_to_name(sd_err));
        vTaskDelay(pdMS_TO_TICKS(300));
        sd = storage_mount(&sd_err);
    }
    if (sd != STORAGE_READY) {
        ESP_LOGE(TAG, "SD card: %s", esp_err_to_name(sd_err));
        err = ld_init();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "loupedeck: %s", esp_err_to_name(err));
        }
        sd_wait_for_card(sd);
    }
    const int newer = config_newer_format();    /* e.g. the card comes from a device with a newer firmware */
    if (newer) {
        snprintf(why, sizeof(why), "config.json on the SD card has the format %d", newer);
        stop_old_firmware(why);
    }

    ESP_ERROR_CHECK(render_init());
    ESP_ERROR_CHECK(actions_init());
    actions_mqtt_on_value(on_mqtt_value);
    /* Scripting is optional: if it cannot start (queue / task / memory), the device I/O, actions, config and the Web UI
     * still come up; script_* then report "unavailable". It replaces the "script" action stub; main.be is loaded after
     * config_init(). */
    err = script_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "script_init: %s (continuing without scripting)", esp_err_to_name(err));
    }
    /* The "service" / "service_dial" types (and the services' schemas) must exist before config_init() validates the stored
     * config. Optional like scripting: without them such actions fail validation / do nothing, the rest keeps working. */
    bool have_services = false, have_spotify = false;
    err = services_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "services_init: %s (continuing without services)", esp_err_to_name(err));
    } else {
        have_services = true;
        if ((err = spotify_init()) != ESP_OK) {
            ESP_LOGE(TAG, "spotify_init: %s (continuing without Spotify)", esp_err_to_name(err));
        } else {
            have_spotify = true;
        }
    }
    config_set_action_validator(actions_validate);
    if (xTaskCreate(ui_task, "ui", 12288, NULL, 4, &s_ui_task) != pdPASS) {
        ESP_LOGE(TAG, "ui task");
        return;
    }
    if (xTaskCreate(haptic_task, "haptic", 3072, NULL, 4, &s_haptic_task) != pdPASS) {
        ESP_LOGE(TAG, "haptic task (continuing without press feedback)");
    }
    err = ip_screen_ui_init(ip_ui_notify);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ip screen: %s (continuing without it)", esp_err_to_name(err));
    }
    ESP_ERROR_CHECK(esp_event_handler_register(CONFIG_EVENT, ESP_EVENT_ANY_ID, on_config_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(LD_EVENT, ESP_EVENT_ANY_ID, on_ld_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_ip_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_LOST_IP, on_ip_event, NULL));

    config_skip_old_pairing(pclink_old_pairing_gone());
    err = config_init();
    if (err == ESP_ERR_NOT_SUPPORTED) {     /* config_newer_format() above could not read the card */
        ESP_LOGE(TAG, "config.json has a newer format: restarting to say so");
        esp_restart();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "config_init: %s", esp_err_to_name(err));
    } else {
        /* Tasks that read the config at once (dial task, image fetcher, Spotify worker) only start after config_init(): they
         * would take the config mutex before it exists. */
        if (have_services && (err = services_start()) != ESP_OK) {
            ESP_LOGE(TAG, "services_start: %s", esp_err_to_name(err));
        }
        if (have_spotify && (err = spotify_start()) != ESP_OK) {
            ESP_LOGE(TAG, "spotify_start: %s", esp_err_to_name(err));
        }
    }
    ESP_ERROR_CHECK(auth_service_init());   /* loads the credential record from NVS (nvs_keep_init() ran above) */
    auth_service_set_ui_notify(auth_ui_notify);
    err = pclink_init();   /* after config_init(): the pairing record lives on the card, next to the config */
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pclink: %s (continuing without the PC agent link)", esp_err_to_name(err));
    }
    if (script_available()) {
        script_data_load();     /* before the Web UI, which can start scripts */
    }
    crashlog_start();
    char page[48];
    crashlog_page(config_active_page_info(page, sizeof(page)));     /* the event of config_init() came before that */
    netif_eth_set_notify(ip_ui_notify);
    err = netif_eth_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ethernet: %s (continuing without network)", esp_err_to_name(err));
    }
    err = webui_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "webui: %s", esp_err_to_name(err));
    }
    err = ld_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "loupedeck: %s", esp_err_to_name(err));
    }
    /* Scripts are loaded last: after the Web UI is up (if main.be ever crashes the firmware, the API is already there
     * on the next boot -- which comes up in safe mode -- to fix or delete it) and after ld_init(), because a main.be
     * that calls ld.vibrate() at top level would otherwise take a mutex that ld_init() has not created yet. */
    if (script_available()) {
        config_storage_info_t si;
        config_storage_info(&si);
        if (si.migrate_failed) {    /* REQ-0026: main.be may be there without the files and settings it needs */
            script_skip_start("the data in the internal flash could not be taken over (tried again at the next boot)");
        } else if ((err = script_start()) != ESP_OK) {
            ESP_LOGE(TAG, "script_start: %s", esp_err_to_name(err));
        }
    }
    ESP_LOGI(TAG, "ready");
}
