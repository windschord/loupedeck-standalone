/* IP address screen (REQ-0036): ip_screen.h with its timers and the state of the network. All functions may be called from any task. */
#pragma once
#include "esp_err.h"
#include "ip_screen.h"

#ifdef __cplusplus
extern "C" {
#endif

/** redraw: called when the screen opens or closes; keep it short (e.g. xTaskNotify). */
esp_err_t ip_screen_ui_init(void (*redraw)(void));
void ip_screen_ui_reset(void);
ip_input_t ip_screen_ui_button(uint8_t id, bool pressed);
ip_input_t ip_screen_ui_touch(uint8_t touch_id, ip_touch_t phase, bool covered);
ip_input_t ip_screen_ui_rotate(void);
void ip_screen_ui_taken(bool pressed);
/** What to show now. setup: no password is set. */
void ip_screen_ui_view(bool setup, ip_view_t *v);

#ifdef __cplusplus
}
#endif
