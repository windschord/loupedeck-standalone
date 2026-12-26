/*
 * Key images shown while the firmware does not start: without a usable SD card, or because it is too old. The texts are bitmaps in the firmware: the label font of
 * the user is on the card and the built-in fonts have no Japanese glyphs. Pure code, tested on the host.
 */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SD_MESSAGE_KEY_SIZE 90

typedef enum {
    SD_MESSAGE_NO_CARD,
    SD_MESSAGE_UNREADABLE,
    SD_MESSAGE_OLD_FIRMWARE,    /* REQ-0051 */
} sd_message_t;

/** Draw the 90x90 RGB565 image of key `index` of a cols x rows grid for `message`; keys without text are black. */
void sd_message_render_key(sd_message_t message, int index, int cols, int rows, uint16_t *out);

#ifdef __cplusplus
}
#endif
