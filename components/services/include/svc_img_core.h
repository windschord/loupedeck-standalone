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

#define SVC_IMG_URL_MAX 160          /* longer URLs are not fetched (they are never truncated) */

/** https:// URL of printable ASCII without blanks / quotes, shorter than SVC_IMG_URL_MAX. */
bool svc_img_url_ok(const char *url);

/** tjpgd output scale (0 = 1:1, 1 = 1:2, 2 = 1:4, 3 = 1:8) that keeps both sides >= target: the largest reduction that still
 *  covers the target (cheaper decode, smaller buffer). 0 when the image is already smaller than target (never upscaled here). */
int svc_img_pick_scale(int w, int h, int target);

/** Fit a decoded RGB565 picture (sw x sh, row-major, tightly packed) into dw x dh: centre-crop to the target aspect ratio, then a
 *  box filter (average of the covered source pixels per channel) when shrinking, nearest when enlarging. false on bad arguments. */
bool svc_img_fit_rgb565(const uint16_t *src, int sw, int sh, uint16_t *dst, int dw, int dh);

/** 64-bit FNV-1a of the URL (0 is never returned: it marks an empty slot). */
uint64_t svc_img_key(const char *url);

typedef struct {
    uint64_t key;                    /* svc_img_key() of the URL, 0 = empty */
    uint32_t used;                   /* logical clock value of the last use */
} svc_imgc_slot_t;

/** Index of the slot holding key, or -1. */
int svc_imgc_find(const svc_imgc_slot_t *s, int n, uint64_t key);
/** Slot to (re)use: the first empty one, else the least recently used. -1 when n <= 0. */
int svc_imgc_victim(const svc_imgc_slot_t *s, int n);

#ifdef __cplusplus
}
#endif
