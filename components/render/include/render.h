#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RENDER_KEY_PIXELS (90 * 90)

/**
 * REQ-0058: a name that does not fit into its place and moves: one of a service (the caption of a render_face_t with `run`,
 * config_knob_disp_t.run), or the one that the user gave, while they operate the key or knob (`touched`). The picture shows its start, px the
 * whole of it in one line, so that a step only takes copying w x h pixels (rt_run_offset()) and sending those.
 * The caller sets touched and frees the result with render_run_free().
 */
typedef struct {
    uint16_t *px;               /* len x h, RGB565 LE; NULL = nothing moves. len == w: the lines of the user's fit when they are one, which stays */
    int len;
    int x, y, w, h;             /* its place on the key / side screen */
    uint32_t id;                /* changes with the text or its place */
    bool touched;               /* in: the user operates this key or knob */
    bool own;                   /* what moves is a name that the user gave */
    bool cut;                   /* such a name does not fit and is at rest: with touched it moves */
} render_run_t;
void render_run_free(render_run_t *r);
/** What the place shows once the text has moved by `off` px (0..len - w): w x h pixels; stride: px from one row of `out` to the next. */
void render_run_copy(const render_run_t *r, int off, uint16_t *out, int stride);

/**
 * Compose a 90x90 RGB565 little-endian key image into `out` (RENDER_KEY_PIXELS uint16_t):
 * background colour, optional icon file CONFIG_ICON_DIR/<icon> (raw RGB565 LE 90x90, covers the
 * whole key), then the label text drawn with LVGL v9 (color/size/position from config_key_t).
 * A missing icon file is not an error (background only).
 *
 * LVGL renders off-screen (an lv_display with a 90x90 FULL-mode draw buffer; no display driver).
 * All LVGL use is serialised by one internal mutex, and it is initialised lazily on first call.
 * Call from a normal task with a >= 8KB stack (the UI task); never from the USB callback context.
 *
 * run (may be NULL): see render_run_t.
 *
 * If CONFIG_FONT_PATH exists it is used through LVGL tiny_ttf (the whole file
 * is held in PSRAM), otherwise the built-in Montserrat (ASCII only) is used.
 */
esp_err_t render_key(const config_key_t *k, uint16_t *out, render_run_t *run);

/**
 * Compose a 60x90 side-screen image (the slot next to a knob) into `out` (LD_SIDE_PIXELS uint16_t, RGB565 LE, row-major
 * 60 wide). Same off-screen LVGL path, fonts and locking as render_key(): background colour, optional icon
 * CONFIG_ICON_DIR/<icon> (raw RGB565 LE 60x90 = CONFIG_SIDE_ICON_BYTES; a file of another size is ignored), label
 * (default small font, centered; what does not fit into the visible part is cut: rt_fit()), and, when d->has_value, the number plus a horizontal or vertical bar
 * (d->bar) filled according to [vmin, vmax]. !d->present renders black.
 * run (may be NULL): see render_run_t.
 */
esp_err_t render_side(const config_knob_disp_t *d, uint16_t *out, render_run_t *run);
/*
 * The frame of the Loupedeck Live covers the edge of the screen (REQ-0053, measured on photos of the device): of a key 5 px on every
 * side are hidden, of a side screen 6 px left and right, and the first 7 rows of the upper and the last 5 of the lower one. Pictures and
 * text (REQ-0056) keep a little more distance, so that they are whole also when looked at from the side.
 */
#define RENDER_SIDE_ART 44   /* side of d->art565; d->art draws it above the text (without its symbol line), inside the visible part */

/** Signature of everything that influences render_side() (same rules as render_key_sig()). */
uint32_t render_side_sig(const config_knob_disp_t *d);

/**
 * What a service wants a key to show (cover art, symbol, caption; see svc_face_t in services). Same off-screen LVGL path: background
 * (face bg, else the key's), the picture (90x90 RGB565 LE, covers the key; art: a smaller square, whole and with nothing over it, the
 * caption in one line below), a built-in icon with the caption below as on any other key, or a caption on a
 * dark strip along the bottom (one line, or two with an ellipsis). A caption configured as the key's label wins over `caption`.
 * Text the font cannot draw is dropped (no tofu), like on the side screens.
 */
typedef struct {
    const uint16_t *image;      /* RENDER_KEY_PIXELS or NULL; art: render_face_art_size() square */
    bool art;
    const char *icon;           /* name of a built-in icon, or NULL: drawn like a key with this icon and the caption as its label (REQ-0063) */
    uint8_t state;              /* with an icon: config_key_state_t, for a key that is not configured as an on/off key */
    char mark[4];               /* config_key_t.state_text for it */
    bool has_fg;                /* colour of icon and caption (else the key's icon and label colour) */
    uint8_t fg[3];
    bool has_bg;
    uint16_t bg565;
    const char *caption;        /* or NULL */
    bool run;                   /* the caption moves when it does not fit */
    bool name;                  /* the caption is a name (REQ-0056): never drawn smaller, its end is cut */
    uint32_t sig;               /* the service's signature of everything above (changes with the content) */
} render_face_t;

/** Side of the picture of a face with art: smaller when there is a name to show below. */
#define RENDER_KEY_ART_MAX 76
int render_face_art_size(const config_key_t *k, const render_face_t *f);

/** run (may be NULL): like render_side(). */
esp_err_t render_key_face(const config_key_t *k, const render_face_t *f, uint16_t *out, render_run_t *run);
/** Signature of render_key_face() (the key's own signature plus the face). */
uint32_t render_key_face_sig(const config_key_t *k, const render_face_t *f);

/** Create the internal mutex early (optional: it is otherwise created on the first render_key()). */
esp_err_t render_init(void);

/**
 * Verify the TTF file at `path` before it replaces label.ttf: render_ttf_check() (bounds validation of everything
 * stb_truetype indexes) followed by a trial parse with the renderer's own loader. ESP_OK = acceptable; otherwise
 * *why (may be NULL) is set to a static reason when one is known. Residual risk for hostile fonts: see README.
 */
esp_err_t render_font_probe(const char *path, const char **why);

/** Signature of everything that influences the rendered image (key fields + render generation). */
uint32_t render_key_sig(const config_key_t *k);

/** Icons or the label font changed on the card: forget cached fonts and change every signature. */
void render_invalidate(void);

typedef enum {
    RENDER_FONT_NONE,     /* no label.ttf on the card: built-in fonts */
    RENDER_FONT_PENDING,  /* file changed, not adopted yet (next redraw) */
    RENDER_FONT_LOADED,   /* label.ttf in use */
    RENDER_FONT_FAILED,   /* label.ttf present but unusable; built-in fonts used, retried on next invalidate */
} render_font_state_t;

/** Result of the last font adoption. *reason (static string, may be NULL arg) explains FAILED. */
render_font_state_t render_font_status(const char **reason);

#ifdef __cplusplus
}
#endif
