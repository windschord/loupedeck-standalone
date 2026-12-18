/*
 * §10 display updates: transfer reassembly (ui + ui_chunk) with validation, and the RAM-only overlay store.
 * Pure logic (malloc/free only); the firmware wraps the store in a mutex.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pl_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/** A fully received and verified update. `img` (malloc'd, rgb565 LE) is owned by whoever holds the struct. */
typedef struct {
    uint32_t seq;
    pl_target_t target;
    bool has_label;
    char label[PL_LABEL_MAX + 1];
    bool has_fg, has_bg;
    uint8_t fg[3], bg[3];
    uint8_t *img;
    size_t img_len;
} pl_update_t;
void pl_update_free(pl_update_t *u);

/** Image size a target requires (§10.1): key 90x90, knob 60x90. */
void pl_target_image_size(const pl_target_t *t, uint32_t *w, uint32_t *h);

#define PL_MAX_PENDING 2    /* concurrent image transfers (each buffers up to 16200 bytes) */

typedef struct {
    bool used;
    pl_msg_t head;          /* the verified `ui` message */
    uint8_t *buf;
    uint32_t got;
    uint64_t started_ms;
} pl_pending_t;

typedef struct {
    pl_pending_t p[PL_MAX_PENDING];
} pl_reasm_t;

void pl_reasm_init(pl_reasm_t *r);
/** Drop every transfer (connection lost, §10.6). */
void pl_reasm_reset(pl_reasm_t *r);
/** Drop transfers older than PL_TRANSFER_TIMEOUT_MS. */
void pl_reasm_expire(pl_reasm_t *r, uint64_t now_ms);
size_t pl_reasm_pending(const pl_reasm_t *r);

/**
 * Feed an already authenticated (MAC + timestamp verified) `ui`. *done = true: `out` is the complete update (text-only).
 * *done = false and PL_OK: chunks follow. Errors are the §9 codes (target / image / size); a new `ui` for a target
 * discards its pending transfer first. The oldest transfer is evicted when all slots are in use.
 */
pl_err_t pl_reasm_ui(pl_reasm_t *r, const pl_msg_t *m, uint64_t now_ms, pl_update_t *out, bool *done);
/** Feed an authenticated `ui_chunk` (data = decoded bytes). On any error the transfer is dropped. */
pl_err_t pl_reasm_chunk(pl_reasm_t *r, const pl_msg_t *m, const uint8_t *data, uint64_t now_ms, pl_update_t *out, bool *done);

/* ---- overlay store (RAM only, never persisted; §10.6) ---- */
typedef struct {
    bool active;
    uint32_t gen;               /* changes with every update of the slot (render signature input) */
    bool has_label;
    char label[PL_LABEL_MAX + 1];
    bool has_fg, has_bg;
    uint8_t fg[3], bg[3];
    uint8_t *img;
    size_t img_len;
} pl_slot_t;

typedef struct {
    pl_slot_t key[PL_KEY_COUNT];
    pl_slot_t knob[PL_KNOB_COUNT];
    uint32_t gen;
} pl_ov_t;

void pl_ov_init(pl_ov_t *o);
/** Replace the slot of u->target with the update; takes ownership of u->img. PL_E_UI_BAD_TARGET if out of range. */
pl_err_t pl_ov_apply(pl_ov_t *o, pl_update_t *u);
/** Returns true if the slot was active. */
bool pl_ov_clear(pl_ov_t *o, const pl_target_t *t);
/** Returns the number of slots that were active. */
size_t pl_ov_clear_all(pl_ov_t *o);
/** Copy the slot out (the label/colours into *view, the image into img_out if non-NULL and img_cap is big enough). */
typedef struct {
    bool active;
    uint32_t gen;
    bool has_label;
    char label[PL_LABEL_MAX + 1];
    bool has_fg, has_bg;
    uint8_t fg[3], bg[3];
    bool has_img;
} pl_ov_view_t;
bool pl_ov_get(const pl_ov_t *o, bool is_knob, uint32_t id, pl_ov_view_t *view, uint8_t *img_out, size_t img_cap);

#ifdef __cplusplus
}
#endif
