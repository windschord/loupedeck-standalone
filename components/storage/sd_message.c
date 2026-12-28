#include "sd_message.h"
#include <string.h>
#include "sd_message_data.h"

#define TEXT_COLS 4
#define WHITE     0xffff

/* REQ-0023: tell the user on the keys to insert a card. REQ-0051: or to flash a newer firmware */
void sd_message_render_key(sd_message_t message, int index, int cols, int rows, uint16_t *out)
{
    memset(out, 0, SD_MESSAGE_KEY_SIZE * SD_MESSAGE_KEY_SIZE * sizeof(*out));
    const uint8_t (*text)[TEXT_COLS][SD_MSG_H * SD_MSG_W / 8];
    int text_rows;
    if (message == SD_MESSAGE_NO_CARD) {
        text = sd_msg_no_card;
        text_rows = sizeof(sd_msg_no_card) / sizeof(sd_msg_no_card[0]);
    } else if (message == SD_MESSAGE_UNREADABLE) {
        text = sd_msg_unreadable;
        text_rows = sizeof(sd_msg_unreadable) / sizeof(sd_msg_unreadable[0]);
    } else if (message == SD_MESSAGE_OLD_FIRMWARE) {
        text = sd_msg_old_firmware;
        text_rows = sizeof(sd_msg_old_firmware) / sizeof(sd_msg_old_firmware[0]);
    } else {
        return;
    }
    if (index < 0 || cols < TEXT_COLS || rows < text_rows) {
        return;
    }
    int col = index % cols;
    int row = index / cols - (rows - text_rows + 1) / 2;    /* vertically centred; one line: the middle row of 3 */
    if (col >= TEXT_COLS || row < 0 || row >= text_rows) {
        return;
    }
    const uint8_t *bits = text[row][col];
    uint16_t *dst = out + (SD_MESSAGE_KEY_SIZE - SD_MSG_H) / 2 * SD_MESSAGE_KEY_SIZE + (SD_MESSAGE_KEY_SIZE - SD_MSG_W) / 2;
    for (int y = 0; y < SD_MSG_H; y++) {
        for (int x = 0; x < SD_MSG_W; x++) {
            if (bits[y * SD_MSG_W / 8 + x / 8] & (0x80 >> (x % 8))) {
                dst[y * SD_MESSAGE_KEY_SIZE + x] = WHITE;
            }
        }
    }
}
