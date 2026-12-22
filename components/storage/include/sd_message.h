/*
 * Key images shown while the SD card is missing or unreadable. The texts are bitmaps in the firmware: the label font of
 * the user is on the card and the built-in fonts have no Japanese glyphs. Pure code, tested on the host.
 */
#pragma once
#include <stdint.h>
#include "storage.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SD_MESSAGE_KEY_SIZE 90

/** Draw the 90x90 RGB565 image of key `index` of a cols x rows grid for `state`; keys without text are black. */
void sd_message_render_key(storage_state_t state, int index, int cols, int rows, uint16_t *out);

#ifdef __cplusplus
}
#endif
