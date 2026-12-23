#include "ip_screen_ui.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "netif_eth.h"

static const char *TAG = "ip_screen";

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static ip_screen_t s_screen;        /* guarded by s_mux */
static esp_timer_handle_t s_hold_timer, s_show_timer;
static void (*s_redraw)(void);

static uint64_t now_ms(void)
{
    return (uint64_t)esp_timer_get_time() / 1000;
}

static void restart(esp_timer_handle_t t, uint32_t ms)
{
    if (t) {
        esp_timer_stop(t);      /* fails when it is not running */
        esp_err_t err = esp_timer_start_once(t, (uint64_t)ms * 1000);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "timer: %s", esp_err_to_name(err));
        }
    }
}

/* After a change under s_mux. A timer that fires late or for an earlier press is harmless: ip_screen_tick() looks at the times. */
static void changed(bool was_open, bool is_open)
{
    if (is_open && !was_open) {
        restart(s_show_timer, IP_SCREEN_SHOW_MS);
    }
    if (is_open != was_open && s_redraw) {
        s_redraw();
    }
}

static void on_timer(void *arg)
{
    (void)arg;
    const uint64_t t = now_ms();
    portENTER_CRITICAL(&s_mux);
    const bool was = s_screen.open;
    ip_screen_tick(&s_screen, t);
    const bool is = s_screen.open;
    portEXIT_CRITICAL(&s_mux);
    changed(was, is);
}

esp_err_t ip_screen_ui_init(void (*redraw)(void))
{
    s_redraw = redraw;
    const esp_timer_create_args_t hold = { .callback = on_timer, .name = "ip_hold" };
    const esp_timer_create_args_t show = { .callback = on_timer, .name = "ip_show" };
    esp_err_t err = esp_timer_create(&hold, &s_hold_timer);
    return err == ESP_OK ? esp_timer_create(&show, &s_show_timer) : err;
}

void ip_screen_ui_reset(void)
{
    portENTER_CRITICAL(&s_mux);
    const bool was = s_screen.open;
    ip_screen_reset(&s_screen);
    portEXIT_CRITICAL(&s_mux);
    changed(was, false);
}

ip_input_t ip_screen_ui_button(uint8_t id, bool pressed)
{
    const uint64_t t = now_ms();
    portENTER_CRITICAL(&s_mux);
    const bool was = s_screen.open;
    const ip_input_t r = ip_screen_button(&s_screen, id, pressed, t);
    const bool is = s_screen.open;
    const bool held = pressed && s_screen.down && id == IP_SCREEN_BUTTON_ID;
    portEXIT_CRITICAL(&s_mux);
    if (held) {
        restart(s_hold_timer, IP_SCREEN_HOLD_MS);
    }
    changed(was, is);
    return r;
}

ip_input_t ip_screen_ui_touch(uint8_t touch_id, ip_touch_t phase, bool covered)
{
    portENTER_CRITICAL(&s_mux);
    const bool was = s_screen.open;
    const ip_input_t r = ip_screen_touch(&s_screen, touch_id, phase, covered);
    const bool is = s_screen.open;
    portEXIT_CRITICAL(&s_mux);
    changed(was, is);
    return r;
}

ip_input_t ip_screen_ui_rotate(void)
{
    portENTER_CRITICAL(&s_mux);
    const ip_input_t r = ip_screen_rotate(&s_screen);
    portEXIT_CRITICAL(&s_mux);
    return r;
}

void ip_screen_ui_taken(bool pressed)
{
    portENTER_CRITICAL(&s_mux);
    const bool was = s_screen.open;
    ip_screen_taken(&s_screen, pressed);
    const bool is = s_screen.open;
    portEXIT_CRITICAL(&s_mux);
    changed(was, is);
}

void ip_screen_ui_view(bool setup, ip_view_t *v)
{
    memset(v, 0, sizeof(*v));
    portENTER_CRITICAL(&s_mux);
    v->open = s_screen.open;
    portEXIT_CRITICAL(&s_mux);
    v->setup = setup;
    if (!v->open && !v->setup) {
        return;
    }
    switch (netif_eth_status(v->ip)) {
    case NETIF_ETH_READY:     v->net = IP_NET_READY; break;
    case NETIF_ETH_NO_LINK:   v->net = IP_NET_NO_CABLE; break;
    case NETIF_ETH_FAILED:    v->net = IP_NET_FAILED; break;
    case NETIF_ETH_ACQUIRING: v->net = IP_NET_ACQUIRING; break;
    }
    netif_eth_hostname(v->host, sizeof(v->host));
}
