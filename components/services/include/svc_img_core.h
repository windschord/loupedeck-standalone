/*
 * Pure helpers of the image helper (components/services/svc_img.c): choice of the JPEG decode scale, fitting a decoded
 * RGB565 picture into a key (centre crop + box filter), the cache key of an image URL and the LRU bookkeeping of the
 * cache slots. No ESP-IDF headers; unit tested on the host (components/services/test/test_svc_img_core.c).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SVC_IMG_URL_MAX 256          /* Spotify's four-cover pictures of playlists need about 190; longer URLs are not fetched (they are never truncated) */

/** https:// URL of printable ASCII without blanks / quotes, shorter than SVC_IMG_URL_MAX. */
bool svc_img_url_ok(const char *url);

/** tjpgd output scale (0 = 1:1, 1 = 1:2, 2 = 1:4, 3 = 1:8) that keeps both sides >= target: the largest reduction that still
 *  covers the target (cheaper decode, smaller buffer). 0 when the image is already smaller than target (never upscaled here). */
int svc_img_pick_scale(int w, int h, int target);

/** Fit a decoded RGB565 picture (sw x sh, row-major, tightly packed) into dw x dh: centre-crop to the target aspect ratio, then a
 *  box filter (average of the covered source pixels per channel) when shrinking, nearest when enlarging. false on bad arguments. */
bool svc_img_fit_rgb565(const uint16_t *src, int sw, int sh, uint16_t *dst, int dw, int dh);

/** Round the corners of a w x h picture: what lies outside a circle of `radius` px in each corner takes the colour bg, the pixels on the
 *  edge are mixed. radius is limited to half the shorter side. */
void svc_img_round_rgb565(uint16_t *px, int w, int h, int radius, uint16_t bg);

/** 64-bit FNV-1a of the URL (0 is never returned: it marks an empty slot). */
uint64_t svc_img_key(const char *url);

typedef struct {
    uint64_t key;                    /* svc_img_key() of the URL, 0 = empty */
    uint32_t used;                   /* logical clock value of the last use */
} svc_imgc_slot_t;

#define SVC_IMGQ_MAX 16
typedef struct {
    uint64_t key;
    const void *owner;               /* the service that asked */
    uint32_t choosers;               /* bit c: the picture is on the screen for chooser c; 0 = for nobody who is choosing */
    char url[SVC_IMG_URL_MAX];
} svc_imgq_job_t;
/** Who chooses by a picture: a knob (1..6), or the key that shows one of its candidates. */
#define SVC_IMGQ_KNOBS 8
#define SVC_IMGQ_KEY(idx) (SVC_IMGQ_KNOBS + (idx))   /* idx 0..23 */
/** Pictures waiting to be fetched, in this order: what a knob would choose now, the other candidates, the rest. */
typedef struct {
    svc_imgq_job_t j[SVC_IMGQ_MAX];
    int n;
} svc_imgq_t;
/** Ask for a picture (url: see svc_img_url_ok()). chooser > 0: a knob's goes before all others, a key's before those that nobody chooses by, and
 *  the picture the same chooser asked for before is dropped if it still waits and no other one wants it (the choice went on). true = the queue
 *  changed: wake the worker; false = it waits already, or the queue is full. */
bool svc_imgq_put(svc_imgq_t *q, uint64_t key, const void *owner, const char *url, int chooser);
/** This chooser does not need the pictures it asked for before any more, except keep (0 = none). */
void svc_imgq_drop(svc_imgq_t *q, int chooser, uint64_t keep);
bool svc_imgq_take(svc_imgq_t *q, svc_imgq_job_t *out);

/** Index of the slot holding key, or -1. */
int svc_imgc_find(const svc_imgc_slot_t *s, int n, uint64_t key);
/** Slot to (re)use: the first empty one, else the least recently used. -1 when n <= 0. */
int svc_imgc_victim(const svc_imgc_slot_t *s, int n);

#ifdef __cplusplus
}
#endif
