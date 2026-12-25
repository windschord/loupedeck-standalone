#pragma once
#include "storage.h"

/**
 * The firmware does not run without its SD card: show on the keys what is wrong with the card, look for a usable card
 * every few seconds and restart as soon as there is one. Never returns. Needs the default event loop and ld_init().
 */
void sd_wait_for_card(storage_state_t state) __attribute__((noreturn));

/** This firmware is older than one that already ran here (REQ-0051): show on the keys to flash a newer one. Never returns, and starts
 *  nothing else, so that nothing that is stored is changed. `why` is for the log. Same needs. */
void old_firmware_wait(const char *why) __attribute__((noreturn));
