#pragma once
#include "storage.h"

/**
 * The firmware does not run without its SD card: show on the keys what is wrong with the card, look for a usable card
 * every few seconds and restart as soon as there is one. Never returns. Needs the default event loop and ld_init().
 */
void sd_wait_for_card(storage_state_t state) __attribute__((noreturn));
