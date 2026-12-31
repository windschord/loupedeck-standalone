/*
 * REQ-0059: pictures that were shown before are kept on the SD card, so that they are there at once after a restart, too.
 *
 * One file of SVC_CARD_SLOTS places of the same size, allocated as a whole: writing a picture changes neither the FAT nor the directory of
 * the settings. Spotify allows only a temporary cache, and asks for encryption: a picture is used for SVC_CARD_KEEP_S at most, every place
 * is sealed with a key of this device (AES-256-GCM, which also shows a place that was not written to its end), and svc_card_delete() removes
 * all of it. Plain POSIX, unit tested on the host (test/test_svc_img_card.c).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SVC_CARD_SLOTS     512                     /* 8 MB */
#define SVC_CARD_KEEP_S    (30 * 24 * 3600)
#define SVC_CARD_PIX_BYTES (90 * 90 * 2)
#define SVC_CARD_SLOT_BYTES 16384                  /* header, picture and tag fit; whole sectors */

typedef struct {
    uint64_t key;                  /* svc_img_key(), 0 = free */
    uint32_t at;                   /* when it was fetched (unix time, s) */
} svc_card_slot_t;

typedef struct {
    uint8_t key[32];
    uint8_t id[8];                 /* tells our places from what an older file left on the card */
} svc_card_secret_t;

typedef enum { SVC_CARD_OK, SVC_CARD_NONE /* no file, or not this picture */, SVC_CARD_FAILED } svc_card_result_t;

/** Is the clock set? now below this means no. */
#define SVC_CARD_CLOCK_SET 1704067200u

/** A place whose picture may not be used any more. false while the clock is not set. */
bool svc_card_expired(const svc_card_slot_t *s, uint32_t now);
/** Place of the picture, or -1 (also when it expired). */
int svc_card_find(const svc_card_slot_t *s, int n, uint64_t key, uint32_t now);
/** Place for a new picture: a free one, else the oldest. */
int svc_card_victim(const svc_card_slot_t *s, int n);

/** Read which pictures the file holds into s[SVC_CARD_SLOTS]. NONE: there is no (complete) file. */
svc_card_result_t svc_card_scan(const char *path, const svc_card_secret_t *k, svc_card_slot_t *s);
/** Allocate the file (its directory exists). FAILED: the card is full or refuses it; nothing is left behind. */
svc_card_result_t svc_card_create(const char *path);
/** pix: SVC_CARD_PIX_BYTES. The caller has read s[slot]; what the file really holds there decides. */
svc_card_result_t svc_card_read(const char *path, const svc_card_secret_t *k, int slot, uint64_t key, void *pix);
svc_card_result_t svc_card_write(const char *path, const svc_card_secret_t *k, int slot, uint64_t key, uint32_t at, const void *pix);
/** Make the picture in this place unreadable. */
svc_card_result_t svc_card_wipe(const char *path, int slot);
/** Delete the file. */
void svc_card_delete(const char *path);

/* AES-256-GCM and random numbers, by the platform (svc_img.c; the test has its own). out: n + 16 bytes. */
bool svc_card_seal(const uint8_t key[32], const uint8_t iv[12], const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t n, uint8_t *out);
bool svc_card_unseal(const uint8_t key[32], const uint8_t iv[12], const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t n, uint8_t *out);
bool svc_card_random(uint8_t *out, size_t n);

#ifdef __cplusplus
}
#endif
