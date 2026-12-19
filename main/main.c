/*
 * Loupedeck-Standalone: standalone network-attached Loupedeck Live controller.
 *
 * Wiring:  Loupedeck (USB) -> ld_* events -> actions (worker task) + script (Berry task)
 *          config/webui   -> CONFIG_EVENT  -> ui task (redraw)
 */
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "loupedeck.h"
#include "netif_eth.h"
#include "config.h"
#include "actions.h"
#include "render.h"
#include "script.h"
#include "services.h"
#include "spotify.h"
#include "webui.h"

static const char *TAG = "main";

#define UI_REDRAW (1u << 0)
#define UI_MQTT   (1u << 1)
#define UI_FORCE  (1u << 2)   /* redraw every key even if unchanged (reconnect / icon or font change) */

#define MAX_KEYS 15
static uint32_t s_sig[MAX_KEYS];  /* signature of what is currently on each key; ui task only */
static bool s_sig_valid[MAX_KEYS];
static uint32_t s_side_sig[LD_KNOB_ID_LAST + 1];   /* side screens, indexed by knob id 1..6; ui task only */
static bool s_side_valid[LD_KNOB_ID_LAST + 1];
static bool s_draw_pending;       /* last DRAW (refresh) failed: resend even if every signature matches */
/* What the device was last told (ui task only): brightness and button colours are sent only when they change, since a
 * knob tick on a side screen redraws on every step. Forgotten on reconnect (UI_FORCE) and when a send fails. */
static int s_sent_brightness = -1;
static bool s_sent_btn_valid[LD_NUM_BUTTONS];
static uint8_t s_sent_btn[LD_NUM_BUTTONS][3];

static TaskHandle_t s_ui_task;

static void ui_notify(uint32_t bits)
{
    if (s_ui_task) {
        xTaskNotify(s_ui_task, bits, eSetBits);
    }
}

static void run_action(cJSON *a)
{
    if (a) {
        actions_submit(a); /* takes ownership; never blocks */
    }
}

/* ------------------------------------------------------------------ event handlers (default event loop task) */

static void on_ld_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    switch (id) {
    case LD_EVT_CONNECTED:
        ui_notify(UI_REDRAW | UI_FORCE);
        break;
    case LD_EVT_DISCONNECTED:
        ESP_LOGW(TAG, "Loupedeck disconnected");
        break;
    case LD_EVT_BUTTON: {
        const ld_button_evt_t *e = data;
        /* script hooks get press AND release; configured actions only fire on press. Both run. */
        /* The configured action belongs to the page that was active when the key was pressed: look it up BEFORE the script
         * hook is queued (the script task may switch the page right after and, on the other core, before this thread
         * continues). */
        cJSON *act = NULL;
        bool dial = e->pressed && e->id >= LD_ID_KNOB_FIRST && e->id <= LD_ID_KNOB_LAST && services_dial_press(e->id);   /* press cycles the dial's modes */
        if (e->pressed && !dial) {
            if (e->id >= LD_ID_BUTTON_FIRST && e->id <= LD_ID_BUTTON_LAST) {
                act = config_dup_button_action(-1, e->id - LD_ID_BUTTON_FIRST);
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
        /* a generated page of keys (Spotify track list) consumes the touch: the configured key underneath must not fire */
        bool consumed = e->phase == LD_TOUCH_START && e->key >= 0 && services_vpage_touch(e->key);
        cJSON *act = (e->phase == LD_TOUCH_START && e->key >= 0 && !consumed) ? config_dup_key_action(-1, e->key) : NULL;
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
        if (id == CONFIG_EVT_PAGE_CHANGED || idx != s_notified_page || strcmp(name, s_notified_name) != 0) {
            script_on_page(name, idx);
        }
        s_notified_page = idx;
        strlcpy(s_notified_name, name, sizeof(s_notified_name));
    }
    if (id == CONFIG_EVT_RELOADED || (id == CONFIG_EVT_PAGE_CHANGED && data)) {
        services_vpage_close();   /* a generated page (track list) belongs to the page it was opened on */
    }
    if (id == CONFIG_EVT_RELOADED || id == CONFIG_EVT_OVERLAY_CLEARED || (id == CONFIG_EVT_PAGE_CHANGED && data)) {
        services_dial_config_changed();   /* rebind dials / redraw their side screens (the service task does the work) */
    }
    ui_notify(id == CONFIG_EVT_RELOADED ? (UI_REDRAW | UI_MQTT) : UI_REDRAW);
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

static void redraw_all(uint16_t *buf, uint16_t *img, bool force)
{
    ld_info_t info;
    if (ld_get_info(&info) != ESP_OK) {
        return;
    }
    if (force) {
        s_sent_brightness = -1;
        memset(s_sent_btn_valid, 0, sizeof(s_sent_btn_valid));
    }
    int bright = config_brightness();
    if (bright != s_sent_brightness) {
        s_sent_brightness = ld_set_brightness((uint8_t)bright) == ESP_OK ? bright : -1;
    }
    for (uint8_t i = 0; i < LD_NUM_BUTTONS; i++) {
        uint8_t c[3] = { 0, 0, 0 };
        config_get_button_color(-1, i, &c[0], &c[1], &c[2]); /* unset -> off */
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
        bool has_face = false;
        if (vpage) {
            memset(&k, 0, sizeof(k));
            k.label_r = k.label_g = k.label_b = 0xFF;
            k.label_size = CONFIG_LABEL_SMALL;
            k.label_pos = CONFIG_LABEL_CENTER;
            has_face = services_vpage_key(i, img, &f);
            k.present = has_face;   /* no face = a blank (black) key */
        } else {
            config_get_key(-1, i, &k);
            if (k.present) {
                /* a service may draw the key itself: cover art, an icon for a control op (never over an explicit label / icon) */
                cJSON *act = config_dup_key_action(-1, i);
                has_face = act && services_key_face(act, !k.label[0] && !k.icon[0], img, &f);
                cJSON_Delete(act);
            }
        }
        render_face_t rf = { 0 };
        if (has_face) {
            rf.image = f.has_image ? img : NULL;
            rf.symbol = f.symbol;
            rf.has_fg = f.has_fg;
            memcpy(rf.fg, f.fg, sizeof(rf.fg));
            rf.has_bg = f.has_bg;
            rf.bg565 = f.bg565;
            rf.caption = f.caption[0] ? f.caption : NULL;
            rf.sig = f.sig;
        }
        uint32_t sig = has_face ? render_key_face_sig(&k, &rf) : render_key_sig(&k);
        if (!force && s_sig_valid[i] && s_sig[i] == sig) {
            continue; /* unchanged: skip LVGL render and USB transfer */
        }
        if ((has_face ? render_key_face(&k, &rf, buf) : render_key(&k, buf)) != ESP_OK) {
            ESP_LOGW(TAG, "render key %d failed", i);
            continue;
        }
        s_sig_valid[i] = false; /* only trusted once the device accepted the frame */
        if (ld_draw_key_ex((uint8_t)i, buf, false) != ESP_OK) {
            ESP_LOGW(TAG, "draw key %d failed", i);
            memset(s_sig_valid, 0, sizeof(s_sig_valid)); /* unknown device state: redraw everything next time */
            return;
        }
        s_sig[i] = sig;
        s_sig_valid[i] = true;
        drawn++;
    }
    if (ld_has_side_screens()) {
        /* side screens next to the knobs (60x90, id 1..6): same signature scheme; the active page's config + overlays */
        for (uint8_t id = LD_KNOB_ID_FIRST; id <= LD_KNOB_ID_LAST; id++) {
            config_knob_disp_t d;
            config_get_knob_display(-1, id, &d);
            uint32_t sig = render_side_sig(&d);
            if (!force && s_side_valid[id] && s_side_sig[id] == sig) {
                continue;
            }
            if (render_side(&d, buf) != ESP_OK) {
                ESP_LOGW(TAG, "render side %d failed", id);
                continue;
            }
            s_side_valid[id] = false;
            if (ld_draw_side_ex(id, buf, false) != ESP_OK) {
                ESP_LOGW(TAG, "draw side %d failed", id);
                memset(s_sig_valid, 0, sizeof(s_sig_valid));
                memset(s_side_valid, 0, sizeof(s_side_valid));
                return;
            }
            s_side_sig[id] = sig;
            s_side_valid[id] = true;
            drawn++;
        }
    }
    if (drawn == 0 && !s_draw_pending) {
        return;
    }
    /* VERIFY: a single DRAW after many FRAMEBUFF writes (upstream refreshes per write) */
    s_draw_pending = ld_refresh() != ESP_OK;
    if (s_draw_pending) {
        ESP_LOGW(TAG, "refresh failed; will resend DRAW on next redraw");
    }
}

static void ui_task(void *arg)
{
    (void)arg;
    uint16_t *buf = heap_caps_malloc(RENDER_KEY_PIXELS * sizeof(uint16_t), MALLOC_CAP_8BIT);
    uint16_t *img = heap_caps_malloc(SVC_FACE_PIXELS * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);   /* cover art of one key at a time */
    if (!buf || !img) {
        ESP_LOGE(TAG, "no memory for key buffers");
        vTaskDelete(NULL);
    }
    for (;;) {
        uint32_t bits = 0;
        xTaskNotifyWait(0, UINT32_MAX, &bits, portMAX_DELAY);
        if (bits & UI_MQTT) {
            char uri[128];
            config_mqtt_uri(uri, sizeof(uri));
            actions_mqtt_set_uri(uri);
        }
        if (bits & UI_REDRAW) {
            redraw_all(buf, img, bits & UI_FORCE);
        }
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    /* Start the lwIP tcpip thread before anything can open a socket: once Spotify is linked, services_init()/the dial task
     * may refresh a token or fetch a list right away, and an lwIP call before esp_netif_init() asserts ("Invalid mbox").
     * netif_eth_start() calls it again later, which is a no-op once it is initialized. */
    ESP_ERROR_CHECK(esp_netif_init());

    ESP_ERROR_CHECK(render_init());
    ESP_ERROR_CHECK(actions_init());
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
    ESP_ERROR_CHECK(esp_event_handler_register(CONFIG_EVENT, ESP_EVENT_ANY_ID, on_config_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(LD_EVENT, ESP_EVENT_ANY_ID, on_ld_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_ip_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_LOST_IP, on_ip_event, NULL));

    err = config_init();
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
        err = script_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "script_start: %s", esp_err_to_name(err));
        }
    }
    ESP_LOGI(TAG, "ready");
}
