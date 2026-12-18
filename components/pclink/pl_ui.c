#include <stdlib.h>
#include <string.h>
#include "pl_crypto.h"
#include "pl_ui.h"

void pl_update_free(pl_update_t *u)
{
    free(u->img);
    u->img = NULL;
    u->img_len = 0;
}

void pl_target_image_size(const pl_target_t *t, uint32_t *w, uint32_t *h)
{
    *w = t->is_knob ? 60 : 90;
    *h = 90;
}

void pl_reasm_init(pl_reasm_t *r)
{
    memset(r, 0, sizeof(*r));
}

static void drop(pl_pending_t *p)
{
    free(p->buf);
    memset(p, 0, sizeof(*p));
}

void pl_reasm_reset(pl_reasm_t *r)
{
    for (size_t i = 0; i < PL_MAX_PENDING; i++) {
        drop(&r->p[i]);
    }
}

void pl_reasm_expire(pl_reasm_t *r, uint64_t now_ms)
{
    for (size_t i = 0; i < PL_MAX_PENDING; i++) {
        if (r->p[i].used && (now_ms < r->p[i].started_ms || now_ms - r->p[i].started_ms > PL_TRANSFER_TIMEOUT_MS)) {
            drop(&r->p[i]);
        }
    }
}

size_t pl_reasm_pending(const pl_reasm_t *r)
{
    size_t n = 0;
    for (size_t i = 0; i < PL_MAX_PENDING; i++) {
        n += r->p[i].used;
    }
    return n;
}

static void fill_update(pl_update_t *out, const pl_msg_t *h)
{
    memset(out, 0, sizeof(*out));
    out->seq = h->u.ui.seq;
    out->target = h->u.ui.target;
    out->has_label = h->u.ui.has_label;
    memcpy(out->label, h->u.ui.label, sizeof(out->label));
    out->has_fg = h->u.ui.has_fg;
    out->has_bg = h->u.ui.has_bg;
    memcpy(out->fg, h->u.ui.fg, 3);
    memcpy(out->bg, h->u.ui.bg, 3);
}

pl_err_t pl_reasm_ui(pl_reasm_t *r, const pl_msg_t *m, uint64_t now_ms, pl_update_t *out, bool *done)
{
    *done = false;
    pl_reasm_expire(r, now_ms);
    if (m->kind != PL_MSG_UI) {
        return PL_E_BAD_REQUEST;
    }
    const pl_target_t *t = &m->u.ui.target;
    if (!pl_target_valid(t)) {
        return PL_E_UI_BAD_TARGET;
    }
    if (m->u.ui.has_label && !pl_label_valid(m->u.ui.label, strlen(m->u.ui.label))) {
        return PL_E_BAD_REQUEST;
    }
    /* a new ui for the same target discards its transfer in progress (§10.3) */
    for (size_t i = 0; i < PL_MAX_PENDING; i++) {
        if (r->p[i].used && r->p[i].head.u.ui.target.is_knob == t->is_knob && r->p[i].head.u.ui.target.id == t->id) {
            drop(&r->p[i]);
        }
    }
    if (!m->u.ui.has_image) {
        fill_update(out, m);
        *done = true;
        return PL_OK;
    }
    uint32_t w, h;
    pl_target_image_size(t, &w, &h);
    if (m->u.ui.size == 0 || m->u.ui.size > PL_IMAGE_MAX) {
        return PL_E_UI_TOO_LARGE;
    }
    bool rgb = strcmp(m->u.ui.format, "rgb565") == 0;
    if (!rgb && strcmp(m->u.ui.format, "png") != 0) {
        return PL_E_BAD_REQUEST;
    }
    if (m->u.ui.w != w || m->u.ui.h != h) {
        return PL_E_UI_BAD_IMAGE;
    }
    /* png is defined by the protocol for the future; this firmware has no decoder (§10.2: not required) */
    if (!rgb || m->u.ui.size != w * h * 2) {
        return PL_E_UI_BAD_IMAGE;
    }
    size_t slot = PL_MAX_PENDING;
    size_t oldest = 0;
    for (size_t i = 0; i < PL_MAX_PENDING; i++) {
        if (!r->p[i].used) {
            slot = i;
            break;
        }
        if (r->p[i].started_ms < r->p[oldest].started_ms) {
            oldest = i;
        }
    }
    if (slot == PL_MAX_PENDING) {
        drop(&r->p[oldest]);
        slot = oldest;
    }
    uint8_t *buf = malloc(m->u.ui.size);
    if (!buf) {
        return PL_E_INTERNAL;
    }
    r->p[slot].used = true;
    r->p[slot].head = *m;
    r->p[slot].buf = buf;
    r->p[slot].got = 0;
    r->p[slot].started_ms = now_ms;
    return PL_OK;
}

pl_err_t pl_reasm_chunk(pl_reasm_t *r, const pl_msg_t *m, const uint8_t *data, uint64_t now_ms, pl_update_t *out, bool *done)
{
    *done = false;
    pl_reasm_expire(r, now_ms);
    if (m->kind != PL_MSG_UI_CHUNK) {
        return PL_E_BAD_REQUEST;
    }
    pl_pending_t *p = NULL;
    for (size_t i = 0; i < PL_MAX_PENDING; i++) {
        if (r->p[i].used && r->p[i].head.u.ui.seq == m->u.chunk.seq) {
            p = &r->p[i];
            break;
        }
    }
    if (!p) {
        return PL_E_UI_SEQ;
    }
    uint32_t size = p->head.u.ui.size;
    if (m->u.chunk.len == 0 || m->u.chunk.len > PL_CHUNK_MAX || m->u.chunk.offset != p->got) {
        drop(p);
        return PL_E_UI_SEQ;
    }
    if ((uint64_t)p->got + m->u.chunk.len > size) {
        drop(p);
        return PL_E_UI_TOO_LARGE;
    }
    memcpy(p->buf + p->got, data, m->u.chunk.len);
    p->got += (uint32_t)m->u.chunk.len;
    bool complete = p->got == size;
    if (m->u.chunk.last != complete) {
        drop(p);
        return PL_E_UI_SEQ;
    }
    if (!complete) {
        return PL_OK;
    }
    uint8_t h[PL_SHA256_LEN];
    pl_sha256(p->buf, size, h);
    if (!pl_ct_eq(h, p->head.u.ui.sha256, sizeof(h))) {
        drop(p);
        return PL_E_UI_HASH;
    }
    fill_update(out, &p->head);
    out->img = p->buf;          /* ownership moves to the update */
    out->img_len = size;
    p->buf = NULL;
    drop(p);
    *done = true;
    return PL_OK;
}

/* ------------------------------------------------------------------ overlay store */

static pl_slot_t *slot_of(pl_ov_t *o, bool is_knob, uint32_t id)
{
    if (is_knob) {
        return id < PL_KNOB_COUNT ? &o->knob[id] : NULL;
    }
    return id < PL_KEY_COUNT ? &o->key[id] : NULL;
}

static void slot_free(pl_slot_t *s)
{
    free(s->img);
    memset(s, 0, sizeof(*s));
}

void pl_ov_init(pl_ov_t *o)
{
    memset(o, 0, sizeof(*o));
}

pl_err_t pl_ov_apply(pl_ov_t *o, pl_update_t *u)
{
    pl_slot_t *s = slot_of(o, u->target.is_knob, u->target.id);
    if (!s) {
        return PL_E_UI_BAD_TARGET;
    }
    slot_free(s);
    s->active = true;
    s->gen = ++o->gen;
    s->has_label = u->has_label;
    memcpy(s->label, u->label, sizeof(s->label));
    s->has_fg = u->has_fg;
    s->has_bg = u->has_bg;
    memcpy(s->fg, u->fg, 3);
    memcpy(s->bg, u->bg, 3);
    s->img = u->img;
    s->img_len = u->img_len;
    u->img = NULL;
    u->img_len = 0;
    return PL_OK;
}

bool pl_ov_clear(pl_ov_t *o, const pl_target_t *t)
{
    pl_slot_t *s = slot_of(o, t->is_knob, t->id);
    if (!s || !s->active) {
        return false;
    }
    slot_free(s);
    o->gen++;
    return true;
}

size_t pl_ov_clear_all(pl_ov_t *o)
{
    size_t n = 0;
    for (uint32_t i = 0; i < PL_KEY_COUNT; i++) {
        n += o->key[i].active;
        slot_free(&o->key[i]);
    }
    for (uint32_t i = 0; i < PL_KNOB_COUNT; i++) {
        n += o->knob[i].active;
        slot_free(&o->knob[i]);
    }
    o->gen++;
    return n;
}

bool pl_ov_get(const pl_ov_t *o, bool is_knob, uint32_t id, pl_ov_view_t *v, uint8_t *img_out, size_t img_cap)
{
    memset(v, 0, sizeof(*v));
    const pl_slot_t *s = slot_of((pl_ov_t *)o, is_knob, id);
    if (!s || !s->active) {
        return false;
    }
    v->active = true;
    v->gen = s->gen;
    v->has_label = s->has_label;
    memcpy(v->label, s->label, sizeof(v->label));
    v->has_fg = s->has_fg;
    v->has_bg = s->has_bg;
    memcpy(v->fg, s->fg, 3);
    memcpy(v->bg, s->bg, 3);
    if (s->img && img_out && img_cap >= s->img_len) {
        memcpy(img_out, s->img, s->img_len);
        v->has_img = true;
    }
    return true;
}
