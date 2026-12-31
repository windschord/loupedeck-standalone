#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "render.h"
#include "render_ttf.h"
#include "render_text.h"
#include "builtin_icons.h"
#include "ld_proto.h"
#include "storage.h"

static const char *TAG = "render";

#define KEY_W 90
#define KEY_H 90
#define KEY_STRIDE (KEY_W * 2)

static SemaphoreHandle_t s_lock;
static lv_display_t *s_disp;
static uint8_t *s_fb;                 /* LVGL FULL-mode draw buffer (RGB565, little-endian in memory) */
static uint32_t s_gen;             /* bumped by render_invalidate() */
static void icon_cache_flush(void);   /* drops the icon data cache; s_lock held */
static bool s_fonts_dirty = true;
static uint8_t *s_ttf_data;           /* whole TTF file, PSRAM */
static size_t s_ttf_len;
static lv_font_t *s_ttf[RT_SIZES];    /* RT_14, RT_20 and RT_28 are created with the file, the others when a text needs them */
static bool s_ttf_bad[RT_SIZES];
static lv_font_t s_builtin[RT_SIZES];

static volatile int s_font_state = RENDER_FONT_NONE;
static const char *volatile s_font_reason = "";

static const uint8_t s_label_size[] = { [CONFIG_LABEL_SMALL] = RT_14, [CONFIG_LABEL_MEDIUM] = RT_20, [CONFIG_LABEL_LARGE] = RT_28 };

/* Lazily created on the first call (UI task) unless render_init() ran first. */
static esp_err_t ensure_lock(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    return s_lock ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t render_init(void)
{
    return ensure_lock();
}

static uint32_t tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    /* Rendering target is s_fb itself (FULL mode); nothing to copy. */
    (void)area; (void)px_map;
    lv_display_flush_ready(disp);
}

static esp_err_t init_locked(void)
{
    if (s_disp) {
        return ESP_OK;
    }
    lv_init();
    /* Without kerning, like the user's own font: the width of a text is the sum of its characters, which the Web UI can add up too (labelFit) */
    static const lv_font_t *const builtin[RT_SIZES] = { &lv_font_montserrat_10, &lv_font_montserrat_12, &lv_font_montserrat_14, &lv_font_montserrat_16,
                                                        &lv_font_montserrat_18, &lv_font_montserrat_20, &lv_font_montserrat_28 };
    for (int i = 0; i < RT_SIZES; i++) {
        s_builtin[i] = *builtin[i];
        s_builtin[i].kerning = LV_FONT_KERNING_NONE;
    }
    lv_tick_set_cb(tick_ms); /* no lv_timer_handler task: we call lv_refr_now() synchronously */
    s_fb = heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN, KEY_H * KEY_STRIDE, MALLOC_CAP_8BIT);
    if (!s_fb) {
        return ESP_ERR_NO_MEM;
    }
    s_disp = lv_display_create(KEY_W, KEY_H);
    if (!s_disp) {
        return ESP_ERR_NO_MEM;
    }
    lv_display_set_default(s_disp);
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(s_disp, s_fb, NULL, KEY_H * KEY_STRIDE, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(s_disp, flush_cb);
    return ESP_OK;
}

static void free_fonts(void)
{
    for (int i = 0; i < RT_SIZES; i++) {
        if (s_ttf[i]) {
            lv_tiny_ttf_destroy(s_ttf[i]);
            s_ttf[i] = NULL;
        }
        s_ttf_bad[i] = false;
    }
    heap_caps_free(s_ttf_data);
    s_ttf_data = NULL;
}

/* Up to `max` bytes of a file on the card; 0 if it cannot be opened. */
static size_t read_file(const char *path, void *buf, size_t max)
{
    storage_lock();
    FILE *f = fopen(path, "rb");
    size_t n = f ? fread(buf, 1, max, f) : 0;
    if (f) {
        fclose(f);
    }
    storage_unlock();
    return n;
}

static bool create_ttf(int size)
{
    s_ttf[size] = lv_tiny_ttf_create_data_ex(s_ttf_data, s_ttf_len, rt_px[size], LV_FONT_KERNING_NONE, LV_TINY_TTF_CACHE_GLYPH_CNT);
    if (!s_ttf[size]) {
        return false;
    }
    s_ttf[size]->fallback = &s_builtin[size];   /* glyphs missing from a subset font (e.g. symbols) */
    return true;
}

/* The font of one of the sizes RT_*. Caller holds s_lock, after init_locked(). */
static const lv_font_t *font_for(int size)
{
    if (s_ttf_data && !s_ttf[size] && !s_ttf_bad[size] && !create_ttf(size)) {
        s_ttf_bad[size] = true;   /* out of memory: until the next load, not a try for every text */
        ESP_LOGW(TAG, "label.ttf: no font of %d px", rt_px[size]);
    }
    /* the size that was created with the file rather than a built-in font, which may lack the characters */
    return s_ttf[size] ? s_ttf[size] : s_ttf[RT_14] ? s_ttf[RT_14] : &s_builtin[size];
}

/* (Re)load CONFIG_FONT_PATH if present. Caller holds s_lock and no LVGL object uses the fonts. */
static void font_failed(const char *why)
{
    ESP_LOGW(TAG, "label.ttf not used: %s (built-in fonts; retried on next invalidate)", why);
    s_font_reason = why;
    s_font_state = RENDER_FONT_FAILED;
}

static void load_fonts(void)
{
    free_fonts();
    s_fonts_dirty = false;
    s_font_reason = "";
    struct stat st;
    if (stat(CONFIG_FONT_PATH, &st) != 0) {
        s_font_state = RENDER_FONT_NONE;
        return;
    }
    if (st.st_size <= 0 || st.st_size > CONFIG_FONT_MAX_BYTES) {
        font_failed("bad file size");
        return;
    }
    s_ttf_data = heap_caps_malloc(st.st_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_ttf_data) {
        font_failed("no PSRAM for font");
        return;
    }
    size_t n = read_file(CONFIG_FONT_PATH, s_ttf_data, st.st_size);
    if (n != (size_t)st.st_size) {
        free_fonts();
        font_failed("font read failed");
        return;
    }
    /* stb_truetype trusts every offset in the file (and LVGL ignores the size): validate first. */
    const char *bad = render_ttf_check(s_ttf_data, (size_t)st.st_size);
    if (bad) {
        free_fonts();
        font_failed(bad);
        return;
    }
    s_ttf_len = n;
    for (size_t i = 0; i < sizeof(s_label_size); i++) {
        if (!create_ttf(s_label_size[i])) {
            free_fonts();
            font_failed("font rejected by TTF loader");
            return;
        }
    }
    s_font_state = RENDER_FONT_LOADED;
    ESP_LOGI(TAG, "label.ttf loaded (%ld bytes)", (long)st.st_size);
}

/*
 * Upload-time check: parse the candidate TTF with the same parser the renderer uses (lv_tiny_ttf -> stb_truetype
 * stbtt_InitFont) before the file replaces the active font. Only the font header/tables are exercised, not every
 * glyph: stb_truetype is not hardened against hostile fonts (see README), this only rejects broken files early.
 */
esp_err_t render_font_probe(const char *path, const char **why)
{
    if (why) {
        *why = NULL;
    }
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 0 || st.st_size > CONFIG_FONT_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (ensure_lock() != ESP_OK) {
        return ESP_ERR_NO_MEM;
    }
    uint8_t *data = heap_caps_malloc(st.st_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) {
        return ESP_ERR_NO_MEM;
    }
    size_t n = read_file(path, data, st.st_size);
    esp_err_t err = ESP_FAIL;
    const char *bad = (n == (size_t)st.st_size) ? render_ttf_check(data, n) : NULL;
    if (bad) {
        if (why) {
            *why = bad;
        }
        err = ESP_ERR_INVALID_ARG;
    } else if (n == (size_t)st.st_size) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        err = init_locked();
        if (err == ESP_OK) {
            lv_font_t *font = lv_tiny_ttf_create_data_ex(data, st.st_size, rt_px[RT_14], LV_FONT_KERNING_NONE, LV_TINY_TTF_CACHE_GLYPH_CNT);
            if (font) {
                lv_tiny_ttf_destroy(font);
            } else {
                err = ESP_ERR_INVALID_ARG;
            }
        }
        xSemaphoreGive(s_lock);
    }
    heap_caps_free(data);
    return err;
}

static uint32_t fnv(uint32_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n--) {
        h = (h ^ *b++) * 16777619u;
    }
    return h;
}

uint32_t render_key_sig(const config_key_t *k)
{
    uint32_t h = 2166136261u;
    uint32_t gen = __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE);
    h = fnv(h, &gen, sizeof(gen));
    h = fnv(h, &k->present, 1);
    h = fnv(h, &k->bg565, sizeof(k->bg565));
    h = fnv(h, k->icon, strnlen(k->icon, sizeof(k->icon)));
    h = fnv(h, "|", 1);
    h = fnv(h, k->label, strnlen(k->label, sizeof(k->label)));
    uint8_t t[11] = { k->label_r, k->label_g, k->label_b, k->label_size, k->label_pos, k->icon_r, k->icon_g, k->icon_b, k->state, k->dimmed, k->notice };
    h = fnv(h, t, sizeof(t));
    h = fnv(h, k->state_text, strnlen(k->state_text, sizeof(k->state_text)));
    uint8_t has_img = k->image565 != NULL;
    h = fnv(h, &has_img, 1);
    return has_img ? fnv(h, &k->image_gen, sizeof(k->image_gen)) : h;
}

void render_invalidate(void)
{
    /* Font-dirty first, then the generation, both under s_lock: whoever observes the new generation
     * (render_key_sig, acquire) is guaranteed that render_key will reload the font before drawing. */
    s_font_state = RENDER_FONT_PENDING;
    if (s_lock && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_fonts_dirty = true;
        icon_cache_flush();
        __atomic_store_n(&s_gen, s_gen + 1, __ATOMIC_RELEASE);
        xSemaphoreGive(s_lock);
    } else { /* no lock yet: render_key has never run, so nothing can be drawn with an old font */
        s_fonts_dirty = true;
        __atomic_store_n(&s_gen, s_gen + 1, __ATOMIC_RELEASE);
    }
}

render_font_state_t render_font_status(const char **reason)
{
    if (reason) {
        *reason = s_font_reason;
    }
    return (render_font_state_t)s_font_state;
}

/*
 * One surface to compose: a key (90x90) or a side screen (60x90). Both are drawn on the same 90x90 LVGL display (FULL
 * mode); a narrower surface only uses its left `w` columns and is cropped row by row when copied out.
 */
typedef struct {
    int w, h;                   /* surface size, <= KEY_W x KEY_H */
    bool present;
    uint16_t bg565;
    const char *icon;           /* name in CONFIG_ICON_DIR, raw RGB565 LE w*h*2 bytes */
    const char *label;
    uint8_t r, g, b;            /* label colour */
    uint8_t size, pos;          /* config_label_size_t / config_label_pos_t */
    bool has_value;             /* side screens: number + bar */
    double value, vmin, vmax;
    uint8_t bar;                /* config_bar_t */
    const uint16_t *ram_image;  /* RGB565 LE w*h, replaces the icon file when set (PC agent overlay) */
    bool side;                  /* side screen: the label is "head\ntext" lines, drawn by draw_side_text() */
    const uint16_t *image;      /* key face: RGB565 LE w*h picture drawn instead of the icon file (cover art) */
    const char *symbol;         /* key face: LVGL symbol, large and centred */
    const char *caption;        /* key face: short text on a dark strip along the bottom */
    bool name;                  /* the caption, or the text of a service, is a name (what the user wrote always is) */
    bool notice;                /* the label is what the device itself has to say */
    uint8_t ir, ig, ib;         /* built-in icon and the bar beside it */
    uint8_t state;              /* keys: config_key_state_t */
    const char *state_text;
    bool dimmed;
    const char *base_label;     /* side screens: the configured label */
    bool choosing, art, art_tag;   /* side screens: see config_knob_disp_t */
    uint8_t row;
    int art_size;               /* keys: art565 is artwork of this size, 0 = none */
    const uint16_t *art565;
    const char *run;            /* the whole text of a service, which moves when it does not fit; NULL = at rest */
    bool own;                   /* the caption is the label of the user */
    bool touched;               /* the user operates it: their own name moves when it does not fit */
} surface_t;

static lv_color_t color565(uint16_t c)
{
    return lv_color_make((c >> 8) & 0xf8, (c >> 3) & 0xfc, (c << 3) & 0xf8);
}

static lv_obj_t *new_rect(lv_obj_t *parent, int x, int y, int w, int h, lv_color_t c)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, c, 0);
    return o;
}

/* Height of a line of text, also between two lines. The fonts with Japanese characters ask for a lot more than the characters need (20 px for one of
 * 14 px); they get as much as the built-in font, or a name would lose its end for empty space. */
static int line_h(int size)
{
    const lv_font_t *font = font_for(size);
    const int lh = lv_font_get_line_height(font), enough = rt_px[size] + 2;
    return font == &s_builtin[size] || lh < enough ? lh : enough;
}

/* How far above its line_h() px a label starts so that the characters are inside them: what is left out of the font's line, except for what is
 * left out below the characters. */
static int line_up(int size)
{
    const lv_font_t *font = font_for(size);
    const int less = lv_font_get_line_height(font) - line_h(size), below = font->base_line - (rt_px[size] * 22 + 50) / 100;
    return below <= 0 ? less : below < less ? less - below : 0;
}

/* The first line of text has its characters inside line_h() px from y when the label is at y - line_up(). */
static lv_obj_t *new_label(lv_obj_t *scr, const surface_t *sf, int width, int size, const char *text, bool keep_readable)
{
    lv_obj_t *lb = lv_label_create(scr);
    lv_obj_set_width(lb, width);
    lv_label_set_long_mode(lb, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(lb, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(lb, font_for(size), 0);
    lv_obj_set_style_text_line_space(lb, line_h(size) - lv_font_get_line_height(font_for(size)), 0);
    lv_obj_set_style_text_color(lb, lv_color_make(sf->r, sf->g, sf->b), 0);
    if (keep_readable) { /* keep text readable over artwork */
        lv_obj_set_style_bg_opa(lb, LV_OPA_40, 0);
        lv_obj_set_style_bg_color(lb, lv_color_black(), 0);
    }
    lv_label_set_text(lb, text);
    return lb;
}

static int text_width(const char *s, const lv_font_t *font)
{
    lv_point_t sz;
    lv_text_get_size(&sz, s, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_EXPAND);
    return (int)sz.x;
}

static bool glyph_cb(void *ctx, uint32_t cp)
{
    lv_font_glyph_dsc_t g;
    return lv_font_get_glyph_dsc((const lv_font_t *)ctx, &g, cp, 0);   /* follows the fallback chain (TTF -> built-in) */
}

static int fit_width(void *ctx, int size, const char *s)
{
    (void)ctx;
    return text_width(s, font_for(size));
}

static int fit_line_h(void *ctx, int size)
{
    (void)ctx;
    return line_h(size);
}

static const rt_fonts_t s_fonts = { .width = fit_width, .line_h = fit_line_h };

static int small_h(void)
{
    return line_h(RT_14);
}

/*
 * REQ-0056. The frame of the device covers the edge of the screen (render.h): of a key 5 px on every side, of a side screen 6 px left and
 * right, 7 at the top of the upper and 5 at the bottom of the lower one. Text stays this far from the edge.
 */
#define KEY_EDGE 7
#define SIDE_EDGE 7        /* left and right */
#define SIDE_EDGE_Y 8
/* Smallest size (rt_fit()): a name, of the user's or from a service, keeps its size, is broken inside a word where it must be, and loses its end when
 * that is not enough; the words and numbers of the device itself
 * get as small as it takes to be whole. */
#define NAME RT_SIZES
#define WORDS RT_10

/* `text` as large as it fits into the box, at most `start`; placed at the top, in the middle or at the bottom of it (config_label_pos_t). */
static lv_obj_t *put_text(lv_obj_t *root, const surface_t *sf, const char *text, int start, int min, int x, int y, int w, int h, int pos,
                          bool readable)
{
    char out[128];
    int lines;
    const int size = rt_fit(text, start, min, w, h, &s_fonts, out, sizeof(out), &lines);
    const int th = lines * line_h(size);
    lv_obj_t *lb = new_label(root, sf, w, size, out, readable);
    lv_obj_set_pos(lb, x, y - line_up(size) + (pos == CONFIG_LABEL_TOP ? 0 : pos == CONFIG_LABEL_BOTTOM ? h - th : (h - th) / 2));
    return lb;
}

/* ---- a text that moves ---- */

#define RUN_TEXT_MAX 416   /* SVC_TEXT_MAX and the symbol before it */
/* The place of a text that may move, what is behind it and whose it is. */
typedef struct {
    int size;                   /* RT_* */
    lv_color_t color, bg;
    int x, y, w, h, pos;        /* the box, and where in it the line is (config_label_pos_t) */
    bool dim;                   /* on the dark strip of a key face, over bg */
    bool own;                   /* a name that the user gave */
} place_t;
/* What the surface being drawn (s_lock held) wants to move: set by put_run(), used by render_surface(). */
static struct {
    bool on, cut;               /* cut: a name that the user gave does not fit and is at rest */
    char text[RUN_TEXT_MAX];
    place_t at;                 /* y, h: the line itself */
} s_run;

/* A text that does not fit into its place at its size (REQ-0058). true: it moves now, in one line, and nothing is drawn here: a name of the
 * service that is to move, or one of the user's while they operate the key or knob. */
static bool put_run(const surface_t *sf, const char *text, const place_t *p)
{
    if (p->own ? !sf->touched : !sf->run) {
        s_run.cut = s_run.cut || p->own;
        return false;
    }
    s_run.on = true;
    s_run.at = *p;
    snprintf(s_run.text, sizeof(s_run.text), "%s", text);
    for (char *c = s_run.text; *c; c++) {
        if (*c == '\n') {
            *c = ' ';
        }
    }
    const int lh = line_h(p->size), room = p->h > lh ? p->h - lh : 0;
    s_run.at.y += p->pos == CONFIG_LABEL_TOP ? 0 : p->pos == CONFIG_LABEL_BOTTOM ? room : room / 2;
    s_run.at.h = lh;
    return true;
}

static bool put_long(const surface_t *sf, const char *text, const place_t *p)
{
    return !rt_whole(text, p->size, p->w, p->h, &s_fonts) && put_run(sf, text, p);
}

static lv_color_t text_rgb(const surface_t *sf)
{
    return lv_color_make(sf->r, sf->g, sf->b);
}

/* What a moving text stands on: the background, or black over a picture of the user's (which would have to be drawn again with every step). */
static lv_color_t behind(const surface_t *sf, bool picture)
{
    return picture || !sf->present ? lv_color_black() : color565(sf->bg565);
}

/* Height of `text` as put_text() draws a name of this size into w x h px. */
static int name_h(const char *text, int size, int w, int h)
{
    char out[128];
    int lines;
    rt_fit(text, size, NAME, w, h, &s_fonts, out, sizeof(out), &lines);
    return lines * line_h(size);
}

/* The name `text` with a line break after its first "/" (rt_break_slash()) if it is whole that way, else as it is. buf: strlen(text) + 2 */
static const char *name_slash(const char *text, int w, int h, char *buf, size_t cap)
{
    const char *two = rt_break_slash(text, w, &s_fonts, buf, cap);
    return rt_whole(two, RT_14, w, h, &s_fonts) ? two : text;
}

static int label_size(const surface_t *sf)
{
    return sf->size < sizeof(s_label_size) ? s_label_size[sf->size] : RT_20;
}

/*
 * Side screen text (no value): lines are separated by '\n'. A single line is a plain label. Several lines: line 1 is the head (a symbol line
 * from a service dial is drawn large: mode icon), the rest is the text, in the space below. A label of the user whose parts do not fit there is one
 * text. See rt_fit() for the sizes and the breaks.
 */
static void draw_side_text(lv_obj_t *root, const surface_t *sf, const char *text, bool readable)
{
    const int w = sf->w - 2 * SIDE_EDGE, bottom = sf->h - SIDE_EDGE_Y;
    const char *nl = strchr(text, '\n');
    const lv_color_t color = text_rgb(sf), bg = behind(sf, readable);
    if (!nl) {
        if (put_long(sf, text, &(place_t){ label_size(sf), color, bg, SIDE_EDGE, SIDE_EDGE_Y, w, bottom - SIDE_EDGE_Y, sf->pos, .own = true })) {
            return;
        }
        put_text(root, sf, text, label_size(sf), NAME, SIDE_EDGE, SIDE_EDGE_Y, w, bottom - SIDE_EDGE_Y, sf->pos, readable);
        return;
    }
    char head[48];
    size_t hl = (size_t)(nl - text);
    if (hl >= sizeof(head)) {
        hl = sizeof(head) - 1;
    }
    memcpy(head, text, hl);
    head[hl] = 0;
    const bool service = rt_is_symbol_line(head);
    const int hsz = service ? RT_28 : label_size(sf);
    const int hh = line_h(hsz), top = SIDE_EDGE_Y + hh + 2;
    static char rest[RUN_TEXT_MAX];   /* s_lock held, like all of the big ones here: the stack of the UI task is small */
    snprintf(rest, sizeof(rest), "%s", nl + 1);
    for (char *c = rest; *c; c++) {
        if (*c == '\n') {
            *c = ' ';
        }
    }
    if (!service && !(rt_whole(head, hsz, w, hh, &s_fonts) && rt_whole(rest, hsz, w, bottom - top, &s_fonts))) {
        const int h = bottom - SIDE_EDGE_Y;
        if (!put_long(sf, text, &(place_t){ hsz, color, bg, SIDE_EDGE, SIDE_EDGE_Y, w, h, CONFIG_LABEL_CENTER, .own = true })) {   /* both parts in one line */
            put_text(root, sf, text, hsz, NAME, SIDE_EDGE, SIDE_EDGE_Y, w, h, CONFIG_LABEL_CENTER, readable);
        }
        return;
    }
    put_text(root, sf, head, hsz, NAME, SIDE_EDGE, SIDE_EDGE_Y, w, hh, CONFIG_LABEL_CENTER, readable);
    if (!rest[0]) {
        return;
    }
    static char two[sizeof(rest) + 1];
    if (service && put_long(sf, rest, &(place_t){ RT_14, color, bg, SIDE_EDGE, top, w, bottom - top, CONFIG_LABEL_CENTER, .own = false })) {
        return;
    }
    const char *t = !service ? rest : sf->name ? name_slash(rest, w, bottom - top, two, sizeof(two)) : rt_break_slash(rest, w, &s_fonts, two, sizeof(two));
    put_text(root, sf, t,
             !service ? hsz : sf->name ? RT_14 : RT_20, service && !sf->name ? WORDS : NAME,
             SIDE_EDGE, top, w, bottom - top, CONFIG_LABEL_CENTER, readable);
}

/* The number of a side screen, w px wide at most: as large as it fits, else in the short k/M/G notation. A number that is cut or loses an end
 * would be a wrong one. Returns the size, or -1 when even the short one is too wide. */
static int fit_number(char *num, size_t cap, double value, int start, int w)
{
    for (int brief = 0; brief < 2; brief++) {
        (brief ? ld_format_value_short : ld_format_value)(num, cap, value);
        for (int size = start; size >= 0; size--) {
            if (text_width(num, font_for(size)) <= w) {
                return size;
            }
        }
    }
    return -1;
}

/*
 * Value layout of a side screen (60x90). horizontal: label on top, number in the middle, bar along the bottom.
 * vertical: bar down the right edge, label/number in the remaining 37px on the left.
 * A label of several lines moves the number down; it has as many as leave room for the number.
 */
static void draw_value(lv_obj_t *scr, const surface_t *sf, const char *label, bool has_icon)
{
    const lv_color_t track = lv_color_make(0x30, 0x30, 0x30);
    const lv_color_t fill = lv_color_make(sf->r, sf->g, sf->b);
    int text_w = sf->w - 2 * SIDE_EDGE;
    if (sf->bar == CONFIG_BAR_HORIZONTAL) {
        const int bx = SIDE_EDGE, bw = text_w, bh = 8, by = sf->h - 16;
        new_rect(scr, bx, by, bw, bh, track);
        int n = ld_bar_fill(sf->value, sf->vmin, sf->vmax, bw);
        if (n > 0) {
            new_rect(scr, bx, by, n, bh, fill);
        }
    } else if (sf->bar == CONFIG_BAR_VERTICAL) {
        const int bw = 8, bx = sf->w - bw - SIDE_EDGE, by = SIDE_EDGE_Y, bh = sf->h - 2 * SIDE_EDGE_Y;
        new_rect(scr, bx, by, bw, bh, track);
        int n = ld_bar_fill(sf->value, sf->vmin, sf->vmax, bh);
        if (n > 0) {
            new_rect(scr, bx, by + bh - n, bw, n, fill);   /* grows upwards */
        }
        text_w = bx - SIDE_EDGE - 1;
    }
    char num[16];
    const int nsz = fit_number(num, sizeof(num), sf->value, sf->bar == CONFIG_BAR_VERTICAL ? RT_14 : RT_20, text_w);
    lv_obj_t *nl = new_label(scr, sf, text_w, nsz < 0 ? 0 : nsz, num, has_icon);
    lv_label_set_long_mode(nl, LV_LABEL_LONG_CLIP);
    const int nh = line_h(nsz < 0 ? 0 : nsz), bottom = sf->bar == CONFIG_BAR_HORIZONTAL ? sf->h - 16 : sf->h - SIDE_EDGE_Y;
    int ny = (sf->h - nh) / 2 - (sf->bar == CONFIG_BAR_HORIZONTAL ? 6 : 0);
    if (sf->label[0]) {
        /* at most 16 px */
        char head[48];   /* first line only (a service dial may send "icon\ntext"; value screens have no room for more) */
        size_t hl = rt_first_line_len(label);
        if (hl >= sizeof(head)) {
            hl = sizeof(head) - 1;
        }
        memcpy(head, label, hl);
        head[hl] = 0;
        const int sz = label_size(sf) < RT_16 ? label_size(sf) : RT_16, lh = line_h(sz);
        const int room = bottom - nh - SIDE_EDGE_Y > lh ? bottom - nh - SIDE_EDGE_Y : lh;
        const place_t at = { sz, text_rgb(sf), behind(sf, has_icon), SIDE_EDGE, SIDE_EDGE_Y, text_w, room, CONFIG_LABEL_TOP, .own = !rt_is_symbol_line(head) };
        if (!put_long(sf, head, &at)) {
            put_text(scr, sf, head, sz, NAME, SIDE_EDGE, SIDE_EDGE_Y, text_w, room, CONFIG_LABEL_TOP, has_icon);
        }
        const int th = name_h(head, sz, text_w, room);   /* also while it moves: the number stays where it is */
        if (th > lh && ny < SIDE_EDGE_Y + th) {
            ny = SIDE_EDGE_Y + th;
        }
    }
    lv_obj_set_pos(nl, SIDE_EDGE, ny - line_up(nsz < 0 ? 0 : nsz));
}

/*
 * Icon data cache (guarded by s_lock): the last few icons keyed by file name + byte size (a name can exist as a 90x90 key
 * icon or a 60x90 side icon) + render generation. Icons are only written by the Web UI, whose POST/DELETE call
 * render_invalidate(): that bumps s_gen, so a stale entry is never served (and render_invalidate() frees them).
 */
#define ICON_CACHE_N 2
static struct {
    char name[48];
    size_t bytes;
    uint32_t gen;
    uint8_t *data;
} s_icache[ICON_CACHE_N];
static int s_icache_next;

static void icon_cache_flush(void)
{
    for (int i = 0; i < ICON_CACHE_N; i++) {
        heap_caps_free(s_icache[i].data);
        memset(&s_icache[i], 0, sizeof(s_icache[i]));
    }
}

static uint8_t *icon_load(const char *name, size_t bytes)
{
    char path[96];
    snprintf(path, sizeof(path), CONFIG_ICON_DIR "/%s", name);
    const size_t max = bytes + 1;   /* one more: a file of the other icon size is not this surface's icon */
    uint8_t *buf = heap_caps_malloc(max, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        buf = heap_caps_malloc(max, MALLOC_CAP_8BIT);
    }
    size_t n = buf ? read_file(path, buf, max) : 0;
    if (n != bytes) {
        ESP_LOGW(TAG, "icon %s: read %u%s of %u bytes", name, (unsigned)n, n > bytes ? " or more" : "", (unsigned)bytes);
        heap_caps_free(buf);
        return NULL;
    }
    return buf;
}

/* s_lock held. The returned buffer stays valid until the lock is released. */
static const uint8_t *icon_cached(const char *name, size_t bytes)
{
    uint32_t gen = __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE);
    for (int i = 0; i < ICON_CACHE_N; i++) {
        if (s_icache[i].data && s_icache[i].gen == gen && s_icache[i].bytes == bytes && !strcmp(s_icache[i].name, name)) {
            return s_icache[i].data;
        }
    }
    uint8_t *data = icon_load(name, bytes);
    if (!data) {
        return NULL;   /* failures are not cached: the file may be uploaded next */
    }
    int slot = s_icache_next;
    s_icache_next = (s_icache_next + 1) % ICON_CACHE_N;
    heap_caps_free(s_icache[slot].data);
    s_icache[slot].data = data;
    s_icache[slot].gen = gen;
    s_icache[slot].bytes = bytes;
    strlcpy(s_icache[slot].name, name, sizeof(s_icache[slot].name));
    return data;
}

/* Large built-in font for symbols (the symbols exist in every built-in Montserrat size, a user TTF may lack them). */
static const lv_font_t *symbol_font(void)
{
#if defined(LV_FONT_MONTSERRAT_48) && LV_FONT_MONTSERRAT_48
    return &lv_font_montserrat_48;
#else
    return &lv_font_montserrat_28;
#endif
}

/* Key face: a symbol centred (shifted up when there is a caption) and a caption on a dark strip at the bottom: one line when it
 * fits, else two lines with an ellipsis. Text the font cannot draw is dropped like on the side screens (no tofu boxes). */
static void draw_face(lv_obj_t *root, const surface_t *sf)
{
    bool cap = sf->caption && sf->caption[0];
    static char clean[RUN_TEXT_MAX];
    clean[0] = 0;
    if (cap) {
        rt_sanitize(clean, sizeof(clean), sf->caption, glyph_cb, (void *)font_for(RT_14), NULL);
        cap = clean[0] != 0;
    }
    char out[128] = "";
    int lines = 0, size = RT_14;
    const int tw = sf->w - 2 * KEY_EDGE, lh = small_h();
    const place_t at = { RT_14, text_rgb(sf), behind(sf, sf->image != NULL), KEY_EDGE, sf->h - KEY_EDGE - 2 * lh, tw, 2 * lh, CONFIG_LABEL_BOTTOM,
                         .dim = true, .own = sf->own };
    const bool moves = cap && put_long(sf, clean, &at);   /* one line, at the bottom */
    if (moves) {
        lines = 1;
    } else if (cap) {
        size = rt_fit(clean, RT_14, sf->name ? NAME : WORDS, tw, 2 * lh, &s_fonts, out, sizeof(out), &lines);
    }
    if (sf->symbol) {
        lv_obj_t *sy = lv_label_create(root);
        lv_obj_set_style_text_font(sy, symbol_font(), 0);
        lv_obj_set_style_text_color(sy, lv_color_make(sf->r, sf->g, sf->b), 0);
        lv_label_set_text(sy, sf->symbol);
        lv_obj_align(sy, LV_ALIGN_CENTER, 0, lines > 1 ? -15 : cap ? -10 : 0);
    }
    if (!cap) {
        return;
    }
    if (moves) {
        lv_obj_set_style_bg_opa(new_rect(root, 0, s_run.at.y, sf->w, lh, lv_color_black()), LV_OPA_70, 0);
        return;
    }
    lv_obj_t *lb = new_label(root, sf, sf->w, size, out, true);   /* the strip is as wide as the key, the text is not */
    lv_obj_set_style_bg_opa(lb, LV_OPA_70, 0);
    lv_obj_align(lb, LV_ALIGN_BOTTOM_MID, 0, -KEY_EDGE);
}

/* ---- built-in icons and on/off keys ---- */

#define DIM_GREY lv_color_make(0x5b, 0x60, 0x6b)

/* The mask must stay valid until the screen was drawn: s_mask is only used with s_lock held, one icon per surface. */
static uint8_t s_mask[BUILTIN_ICON_LARGE * BUILTIN_ICON_LARGE];
static lv_image_dsc_t s_mask_dsc;

static void put_icon(lv_obj_t *root, const builtin_icon_t *ic, int size, lv_color_t color, int x, int y)
{
    builtin_icon_expand(size == BUILTIN_ICON_LARGE ? ic->large : ic->small, size, s_mask);
    lv_image_cache_drop(&s_mask_dsc);
    s_mask_dsc = (lv_image_dsc_t){
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = size, .h = size, .stride = size },
        .data_size = (uint32_t)(size * size),
        .data = s_mask,
    };
    lv_obj_t *img = lv_image_create(root);
    lv_image_set_src(img, &s_mask_dsc);
    lv_obj_set_style_image_recolor(img, color, 0);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
    lv_obj_set_pos(img, x, y);
}

/* Text in `color`, at most small, in the middle of the box. */
static void put_small(lv_obj_t *root, const surface_t *sf, const char *text, int min, lv_color_t color, int x, int y, int w, int h, lv_text_align_t align)
{
    lv_obj_t *lb = put_text(root, sf, text, RT_14, min, x, y, w, h, CONFIG_LABEL_CENTER, false);
    lv_obj_set_style_text_color(lb, color, 0);
    lv_obj_set_style_text_align(lb, align, 0);
}

/* One line of it, in a line of the small font at x, y. */
static void put_line(lv_obj_t *root, const surface_t *sf, const char *text, int min, lv_color_t color, int x, int y, int w, lv_text_align_t align)
{
    put_small(root, sf, text, min, color, x, y, w, small_h(), align);
}

/* A number from fit_number() in a line of the small font at x, y. */
static void put_number(lv_obj_t *root, const surface_t *sf, const char *num, int size, lv_color_t color, int x, int y, int w, lv_text_align_t align)
{
    if (size < 0) {
        size = 0;
    }
    lv_obj_t *lb = new_label(root, sf, w, size, num, false);
    lv_label_set_long_mode(lb, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_color(lb, color, 0);
    lv_obj_set_style_text_align(lb, align, 0);
    lv_obj_set_pos(lb, x, y + (small_h() - line_h(size)) / 2 - line_up(size));
}

/* REQ-0040: built-in icon with the label below it, small: in one line, or in the room below an icon that stands at the top */
static void draw_icon_key(lv_obj_t *root, const surface_t *sf, const builtin_icon_t *ic, const char *label)
{
    const lv_color_t color = sf->dimmed ? DIM_GREY : lv_color_make(sf->ir, sf->ig, sf->ib);
    const lv_color_t text = sf->dimmed ? DIM_GREY : lv_color_make(sf->r, sf->g, sf->b);
    const int lh = small_h(), x = (sf->w - BUILTIN_ICON_LARGE) / 2, w = sf->w - 2 * KEY_EDGE;
    const int below = KEY_EDGE + BUILTIN_ICON_LARGE, room = sf->h - KEY_EDGE - below;
    if (room >= 2 * lh && name_h(label, RT_14, w, room) > lh) {
        put_icon(root, ic, BUILTIN_ICON_LARGE, color, x, KEY_EDGE);
        if (!put_long(sf, label, &(place_t){ RT_14, text, behind(sf, false), KEY_EDGE, below, w, room, CONFIG_LABEL_CENTER, .own = true })) {
            put_small(root, sf, label, NAME, text, KEY_EDGE, below, w, room, LV_TEXT_ALIGN_CENTER);
        }
        return;
    }
    put_icon(root, ic, BUILTIN_ICON_LARGE, color, x, label[0] ? (sf->h - lh - 8 - BUILTIN_ICON_LARGE) / 2 + 3 : (sf->h - BUILTIN_ICON_LARGE) / 2);
    if (label[0]) {
        const int y = sf->h - lh - 8;
        if (!put_long(sf, label, &(place_t){ RT_14, text, behind(sf, false), KEY_EDGE, y, w, lh, CONFIG_LABEL_CENTER, .own = true })) {
            put_line(root, sf, label, NAME, text, KEY_EDGE, y, w, LV_TEXT_ALIGN_CENTER);
        }
    }
}

/* REQ-0042: on = filled with the icon colour, off = the key's own background, both with a dot and a text; not known = "--", no dot. A label of two
 * lines moves the state and the icon up. */
static void draw_state_key(lv_obj_t *root, const surface_t *sf, const builtin_icon_t *ic, const char *label)
{
    const bool on = sf->state == CONFIG_STATE_ON;
    const lv_color_t fill = lv_color_make(sf->ir, sf->ig, sf->ib);
    const lv_color_t contrast = rt_dark_text_on(sf->ir, sf->ig, sf->ib) ? lv_color_make(0x0b, 0x0c, 0x0f) : lv_color_white();
    const lv_color_t grey = lv_color_make(0x9c, 0xa3, 0xaf);
    const int lh = small_h();
    const int x = 10, w = sf->w - x - KEY_EDGE;
    const bool two = !sf->notice && sf->h - 2 * KEY_EDGE - BUILTIN_ICON_SMALL >= 3 * lh && name_h(label, RT_14, w, 2 * lh) > lh;
    const int ly = two ? sf->h - KEY_EDGE - 2 * lh : sf->h - lh - 7;
    if (on) {
        new_rect(root, 0, 0, sf->w, sf->h, fill);
    }
    if (ic) {
        put_icon(root, ic, BUILTIN_ICON_SMALL, on ? contrast : sf->dimmed ? DIM_GREY : fill, x + 1, two ? KEY_EDGE : 11);
    }
    if (sf->state != CONFIG_STATE_UNKNOWN) {
        lv_obj_t *dot = new_rect(root, sf->w - 18, 10, 9, 9, on ? contrast : lv_color_make(0x4b, 0x4f, 0x59));
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    }
    char st[32];
    rt_sanitize(st, sizeof(st), sf->state_text[0] ? sf->state_text : on ? "On" : sf->state == CONFIG_STATE_OFF ? "Off" : "--", glyph_cb,
                (void *)font_for(RT_14), NULL);
    put_line(root, sf, st, WORDS, on ? contrast : sf->dimmed ? DIM_GREY : grey, x, two ? ly - lh : ly - lh - 1, w, LV_TEXT_ALIGN_LEFT);
    const lv_color_t color = on ? contrast : sf->dimmed ? DIM_GREY : text_rgb(sf);
    const int h = two ? 2 * lh : lh;
    const place_t at = { RT_14, color, on ? fill : behind(sf, false), x, ly, w, h, CONFIG_LABEL_CENTER, .own = true };
    if (sf->notice || !put_long(sf, label, &at)) {
        put_small(root, sf, label, sf->notice ? WORDS : NAME, color, x, ly, w, h, LV_TEXT_ALIGN_LEFT);
    }
}

/* "Press to choose": a bar of `h` px that ends at `bottom`. The candidate above it is not chosen yet. */
static void put_press(lv_obj_t *root, const surface_t *sf, int bottom, int h)
{
    const int w = sf->w - 2 * SIDE_EDGE;
    lv_obj_t *bar = new_rect(root, SIDE_EDGE, bottom - h, w, h, lv_color_make(sf->r, sf->g, sf->b));
    lv_obj_set_style_radius(bar, 4, 0);
    put_line(root, sf, "Press", WORDS, rt_dark_text_on(sf->r, sf->g, sf->b) ? lv_color_make(0x0b, 0x0c, 0x0f) : lv_color_white(), SIDE_EDGE,
             bottom - h + (h - small_h()) / 2, w, LV_TEXT_ALIGN_CENTER);
}

/* sf->art565, `size` px square, centred at the top `ay`; a note in a grey box while there is no picture. */
static void put_art(lv_obj_t *root, const surface_t *sf, int size, int ay, lv_image_dsc_t *dsc)
{
    const int ax = (sf->w - size) / 2;
    if (sf->art565) {
        *dsc = (lv_image_dsc_t){
            .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = size, .h = size, .stride = size * 2 },
            .data_size = (uint32_t)(size * size * 2),
            .data = (const uint8_t *)sf->art565,
        };
        lv_image_cache_drop(dsc);
        lv_obj_t *img = lv_image_create(root);
        lv_image_set_src(img, dsc);
        lv_obj_set_pos(img, ax, ay);
    } else {
        lv_obj_t *box = new_rect(root, ax, ay, size, size, lv_color_make(0x33, 0x36, 0x3d));
        lv_obj_set_style_radius(box, 4, 0);
        lv_obj_t *sy = new_label(root, sf, size, RT_28, LV_SYMBOL_AUDIO, false);
        lv_obj_set_style_text_color(sy, lv_color_make(0x9c, 0xa3, 0xaf), 0);
        lv_obj_set_pos(sy, ax, ay + (size - lv_font_get_line_height(font_for(RT_28))) / 2);
    }
}

/* REQ-0053: artwork on a key: the whole picture inside the frame, the name below in one line. */
#define KEY_ART_NAMED 56
static void draw_art_key(lv_obj_t *root, const surface_t *sf, lv_image_dsc_t *dsc)
{
    static char clean[RUN_TEXT_MAX];
    clean[0] = 0;
    if (sf->caption) {
        rt_sanitize(clean, sizeof(clean), sf->caption, glyph_cb, (void *)font_for(RT_14), NULL);
    }
    put_art(root, sf, sf->art_size, KEY_EDGE, dsc);
    if (sf->art_size < RENDER_KEY_ART_MAX && clean[0]) {
        const int top = KEY_EDGE + sf->art_size, room = sf->h - KEY_EDGE - top;
        const int w = sf->w - 2 * KEY_EDGE;
        if (put_long(sf, clean, &(place_t){ RT_14, text_rgb(sf), behind(sf, false), KEY_EDGE, top, w, room, CONFIG_LABEL_CENTER, .own = sf->own })) {
            return;
        }
        put_text(root, sf, clean, RT_14, sf->name ? NAME : WORDS, KEY_EDGE, top + (room - small_h()) / 2, w, small_h(), CONFIG_LABEL_CENTER, false);
    }
}

/* REQ-0050, REQ-0053: a playlist or a song: its whole picture (nothing is drawn over it), the name below in one line while choosing, else in
 * two. Both stay inside the part that the frame leaves visible: the upper and the lower side screen are shifted towards the middle one. */
static void draw_art_side(lv_obj_t *root, const surface_t *sf, const char *label, lv_image_dsc_t *dsc)
{
    const int height = 78, ay = sf->row == 0 ? 9 : sf->row == 1 ? 6 : 3;
    put_art(root, sf, RENDER_SIDE_ART, ay, dsc);
    const char *text = rt_skip_symbol_line(label, NULL);
    const lv_color_t color = text_rgb(sf), bg = behind(sf, false);
    static char tagged[RUN_TEXT_MAX];
    if (sf->art_tag && text > label) {
        snprintf(tagged, sizeof(tagged), "%.*s %s", (int)(text - label - 1), label, text);   /* without the line break */
        text = tagged;
    }
    const int lh = small_h(), w = sf->w - 2 * SIDE_EDGE, top = ay + RENDER_SIDE_ART, room = height - RENDER_SIDE_ART;
    if (sf->choosing) {
        const int press = room - lh > lh ? lh : room > lh ? room - lh : 0;   /* a tall font of the user's: the bar gives way, not the name */
        const int free = room - press, y = free > lh ? top + (free - lh) / 2 : top;
        if (!put_long(sf, text, &(place_t){ RT_14, color, bg, SIDE_EDGE, y, w, lh, CONFIG_LABEL_CENTER, .own = false })) {
            put_text(root, sf, text, RT_14, sf->name ? NAME : WORDS, SIDE_EDGE, top + (room - press - lh) / 2, w, lh, CONFIG_LABEL_CENTER, false);
        }
        if (press) {
            put_press(root, sf, top + room, press);
        }
        return;
    }
    if (put_long(sf, text, &(place_t){ RT_14, color, bg, SIDE_EDGE, top, w, room, CONFIG_LABEL_CENTER, .own = false })) {
        const char *name = rt_skip_symbol_line(label, NULL);
        if (text == tagged && room >= 2 * lh) {   /* the symbol stays in sight, above the name */
            char tag[16];
            snprintf(tag, sizeof(tag), "%.*s", (int)(name - label - 1), label);
            const int first = top + (room - 2 * lh) / 2;
            put_line(root, sf, tag, WORDS, color, SIDE_EDGE, first, w, LV_TEXT_ALIGN_CENTER);
            snprintf(s_run.text, sizeof(s_run.text), "%s", name);
            s_run.at.y = first + lh;
        }
        return;
    }
    put_text(root, sf, text, RT_14, sf->name ? NAME : WORDS, SIDE_EDGE, top, w, room, CONFIG_LABEL_CENTER, false);
}

/* REQ-0040 / REQ-0041: side screen with a built-in icon. The symbol a service dial sends as its first line is left out (the icon
 * takes its place). Without a value: icon, text below. With a value: icon, number beside it, label, and the amount as a bar. */
static void draw_icon_side(lv_obj_t *root, const surface_t *sf, const builtin_icon_t *ic, const char *label)
{
    const lv_color_t color = sf->dimmed ? DIM_GREY : lv_color_make(sf->ir, sf->ig, sf->ib);
    const lv_color_t text_color = sf->dimmed ? DIM_GREY : lv_color_make(sf->r, sf->g, sf->b);
    const int lh = small_h(), w = sf->w - 2 * SIDE_EDGE;
    bool symbol;
    const char *text = rt_skip_symbol_line(label, &symbol);
    if (symbol && (!text[0] || !strcmp(text, "--"))) {   /* only a value, or nothing known: tell what the knob is for */
        text = sf->base_label;
    }
    const bool service = symbol && text != sf->base_label;
    if (!sf->has_value) {
        const int sh = sf->h - (sf->choosing && sf->row == 2 ? 6 : 0);   /* the frame covers the last rows of the lower one */
        const int left = sh - BUILTIN_ICON_SMALL - 5 - lh;
        const int press = !sf->choosing || left < 0 ? 0 : left < lh ? left : lh;   /* takes the place of the third line; gives way to a tall font of the user's */
        const int fit = (sh - press - BUILTIN_ICON_SMALL - 5) / lh;
        const int max = press ? 2 : 3;
        char two[104], out[128];
        int lines, th = 0, size = RT_14;
        const bool words = service && !sf->name;
        const int room = (max < fit ? max : fit) * lh;
        const char *t = words ? rt_break_slash(text, w, &s_fonts, two, sizeof(two)) : name_slash(text, w, room, two, sizeof(two));
        const bool moves = text[0] && fit > 0 && !rt_whole(t, RT_14, w, room, &s_fonts) &&
                           put_run(sf, text, &(place_t){ RT_14, text_color, behind(sf, false), SIDE_EDGE, 0, w, lh, CONFIG_LABEL_TOP, .own = !service });
        if (moves) {
            th = lh;
        } else if (text[0] && fit > 0) {
            size = rt_fit(t, RT_14, words ? WORDS : NAME, w, room, &s_fonts, out, sizeof(out), &lines);
            th = lines * line_h(size);
        }
        const int top = (sh - press - BUILTIN_ICON_SMALL - (th ? 5 + th : 0)) / 2;
        if (press) {
            put_press(root, sf, sh, press);
        }
        put_icon(root, ic, BUILTIN_ICON_SMALL, color, (sf->w - BUILTIN_ICON_SMALL) / 2, top);
        if (moves) {
            s_run.at.y = top + BUILTIN_ICON_SMALL + 5;
        } else if (th) {
            lv_obj_t *lb = new_label(root, sf, w, size, out, false);
            lv_obj_set_style_text_color(lb, text_color, 0);
            lv_obj_set_pos(lb, SIDE_EDGE, top + BUILTIN_ICON_SMALL + 5 - line_up(size));
        }
        return;
    }
    const lv_color_t track = lv_color_make(0x33, 0x36, 0x3d);
    char num[16];
    if (sf->bar == CONFIG_BAR_VERTICAL) {
        const int bw = 8, bx = sf->w - bw - SIDE_EDGE, bh = sf->h - 2 * SIDE_EDGE_Y, n = ld_bar_fill(sf->value, sf->vmin, sf->vmax, bh);
        new_rect(root, bx, SIDE_EDGE_Y, bw, bh, track);
        if (n > 0) {
            new_rect(root, bx, SIDE_EDGE_Y + bh - n, bw, n, color);
        }
        put_icon(root, ic, BUILTIN_ICON_SMALL, color, (SIDE_EDGE + bx - BUILTIN_ICON_SMALL) / 2, 14);
        const int nw = bx - SIDE_EDGE - 1, size = fit_number(num, sizeof(num), sf->value, RT_14, nw);
        put_number(root, sf, num, size, text_color, SIDE_EDGE, 52, nw, LV_TEXT_ALIGN_CENTER);
        return;
    }
    const int ix = SIDE_EDGE - 2;   /* the drawing itself starts 2 px inside its square */
    const int nx = ix + BUILTIN_ICON_SMALL, beside = sf->w - SIDE_EDGE - nx, size = fit_number(num, sizeof(num), sf->value, RT_14, beside);
    put_icon(root, ic, BUILTIN_ICON_SMALL, color, ix, 7);
    if (size >= 0) {
        put_number(root, sf, num, size, text_color, nx, 7 + (BUILTIN_ICON_SMALL - lh) / 2, beside, LV_TEXT_ALIGN_RIGHT);
    } else {
        fit_number(num, sizeof(num), sf->value, RT_14, w);   /* too wide for its place: in the line of the label */
        text = num;
    }
    char head[48];
    snprintf(head, sizeof(head), "%.*s", (int)rt_first_line_len(text), text);
    const int y = 47 - (44 - lh) / 2;   /* one line at 47, or two between the icon and the bar */
    if (text == num || (service && !sf->name)) {
        put_line(root, sf, head, WORDS, text_color, SIDE_EDGE, 47, w, LV_TEXT_ALIGN_CENTER);
    } else if (!put_long(sf, head, &(place_t){ RT_14, text_color, behind(sf, false), SIDE_EDGE, y, w, 44, CONFIG_LABEL_CENTER, .own = !service })) {
        put_small(root, sf, head, NAME, text_color, SIDE_EDGE, y, w, 44, LV_TEXT_ALIGN_CENTER);
    }
    if (sf->bar == CONFIG_BAR_HORIZONTAL) {
        const int n = ld_bar_fill(sf->value, sf->vmin, sf->vmax, w);
        new_rect(root, SIDE_EDGE, sf->h - 15, w, 7, track);
        if (n > 0) {
            new_rect(root, SIDE_EDGE, sf->h - 15, n, 7, color);
        }
    }
}

/* Start with an empty screen in the background colour; returns the w x h container to draw into: alignment is relative to it, not to the
 * 90x90 display. */
static lv_obj_t *new_screen(lv_color_t bg, int w, int h)
{
    lv_obj_t *scr = lv_display_get_screen_active(s_disp);
    lv_obj_clean(scr);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(scr, bg, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *root = lv_obj_create(scr);
    lv_obj_remove_style_all(root);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_size(root, w, h);
    return root;
}

static void refresh(void)
{
    lv_obj_invalidate(lv_display_get_screen_active(s_disp)); /* FULL mode: guarantee a full redraw even when nothing visibly changed */
    lv_refr_now(s_disp);
}

/* The whole text of s_run in one line, drawn piece by piece on the 90x90 display. false: it does not move after all (no memory,
 * no room for the line). */
static bool draw_run(int surface_h, render_run_t *r)
{
    const place_t *at = &s_run.at;
    const lv_font_t *font = font_for(at->size);
    const int h = at->h, len = text_width(s_run.text, font);
    if (at->y < 0 || at->y + h > surface_h || len <= 0 || (len <= at->w && !at->own)) {
        return false;
    }
    uint16_t *px = heap_caps_malloc((size_t)len * h * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!px) {
        ESP_LOGW(TAG, "no memory for a text of %d px", len);
        return false;
    }
    for (int x = 0; x < len; x += KEY_W) {
        lv_obj_t *root = new_screen(at->bg, KEY_W, KEY_H);
        if (at->dim) {
            lv_obj_set_style_bg_opa(new_rect(root, 0, 0, KEY_W, KEY_H, lv_color_black()), LV_OPA_70, 0);
        }
        lv_obj_t *lb = lv_label_create(root);
        lv_label_set_long_mode(lb, LV_LABEL_LONG_CLIP);
        lv_obj_set_size(lb, len + 1, lv_font_get_line_height(font));
        lv_obj_set_style_text_font(lb, font, 0);
        lv_obj_set_style_text_color(lb, at->color, 0);
        lv_label_set_text(lb, s_run.text);
        lv_obj_set_pos(lb, -x, -line_up(at->size));
        refresh();
        const int w = len - x < KEY_W ? len - x : KEY_W;
        for (int y = 0; y < h; y++) {
            memcpy(px + (size_t)y * len + x, s_fb + (size_t)y * KEY_STRIDE, (size_t)w * 2);
        }
    }
    r->px = px;
    r->len = len;
    r->w = len < at->w ? len : at->w;   /* lines of the user's that fit when they are one: shown at rest */
    r->x = at->x + (at->w - r->w) / 2;
    r->y = at->y;
    r->h = h;
    r->own = at->own;
    const int place[5] = { r->x, r->y, r->w, r->h, at->size };
    r->id = fnv(fnv(2166136261u, s_run.text, strlen(s_run.text)), place, sizeof(place));
    return true;
}

void render_run_free(render_run_t *r)
{
    heap_caps_free(r->px);
    memset(r, 0, sizeof(*r));
}

void render_run_copy(const render_run_t *r, int off, uint16_t *out, int stride)
{
    const int max = r->len - r->w;
    off = off < 0 ? 0 : off > max ? max : off;
    for (int y = 0; y < r->h; y++) {
        memcpy(out + (size_t)y * stride, r->px + (size_t)y * r->len + off, (size_t)r->w * 2);
    }
}

static esp_err_t render_surface(surface_t *sf, uint16_t *out, render_run_t *run)
{
    if (run) {
        const bool touched = run->touched;
        *run = (render_run_t){ .touched = touched };
        sf->touched = touched;
    } else {
        sf->run = NULL;
    }
    if (ensure_lock() != ESP_OK) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = init_locked();
    if (err != ESP_OK) {
        xSemaphoreGive(s_lock);
        return err;
    }
    if (s_fonts_dirty) {
        load_fonts();
    }

    /* Icon: raw RGB565 LE (w*h*2 bytes), wrapped as an LVGL image descriptor (read-only, no copy). The data comes from a
     * small cache (owned by s_lock) so a side screen whose value changes with every knob tick does not re-read the file.
     * A RAM image (PC agent overlay) takes the place of the icon file. */
    const size_t icon_bytes = (size_t)sf->w * sf->h * 2;
    const uint8_t *icon_src = sf->ram_image ? (const uint8_t *)sf->ram_image : NULL;
    if (!icon_src && sf->present && sf->icon[0] && config_icon_name_valid(sf->icon)) {
        icon_src = icon_cached(sf->icon, icon_bytes);
    }
    if (sf->image) {
        icon_src = (const uint8_t *)sf->image;   /* generated picture (cover art): the caller keeps it alive during this call */
    }
    lv_image_dsc_t dsc = {
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = sf->w, .h = sf->h, .stride = sf->w * 2 },
        .data_size = icon_bytes,
        .data = icon_src,
    };

    /*
     * `dsc` lives on the stack, so its address repeats between calls. If an LVGL image cache is ever enabled
     * (LV_CACHE_DEF_SIZE > 0) an entry keyed by that address would serve a stale icon: drop it before and after
     * every use (sdkconfig.defaults also pins the cache size to 0).
     */
    lv_image_cache_drop(&dsc);
    const lv_color_t bg = sf->present ? color565(sf->bg565) : lv_color_black();
again:
    s_run.on = s_run.cut = false;
    lv_obj_t *root = new_screen(bg, sf->w, sf->h);
    if (icon_src) {
        lv_obj_t *img = lv_image_create(root);
        lv_image_set_src(img, &dsc);
        lv_obj_set_pos(img, 0, 0);
    }
    lv_image_dsc_t art_dsc;   /* like dsc: valid until the screen was drawn */
    if (sf->art_size) {
        draw_art_key(root, sf, &art_dsc);
    } else if (sf->present && (sf->symbol || (sf->caption && sf->caption[0]))) {
        draw_face(root, sf);
    }
    /* Side screens: replace what the font cannot draw (no tofu boxes; e.g. a Japanese track title without a user TTF). */
    static char clean[RUN_TEXT_MAX], whole[RUN_TEXT_MAX];
    const char *text = sf->label;
    if (sf->side && sf->present) {
        if (sf->run) {   /* the first line of the label is the symbol of the mode; its text is cut */
            const size_t head = rt_first_line_len(sf->label);
            snprintf(whole, sizeof(whole), "%.*s\n%s", (int)head, sf->label, sf->run);
            for (char *c = whole; *c; c++) {   /* a name with a line break of its own is one line, too */
                if (*c == '\n' && c != whole + head) {
                    *c = ' ';
                }
            }
        }
        rt_sanitize(clean, sizeof(clean), sf->run ? whole : sf->label, glyph_cb, (void *)font_for(RT_20), NULL);
        text = clean;
    }
    const builtin_icon_t *ic = icon_src || !sf->present || sf->art_size || (sf->symbol && !sf->side) ? NULL : builtin_icon_find(config_icon_builtin(sf->icon));
    const bool state_key = sf->present && !sf->side && !icon_src && !sf->symbol && !sf->art_size && sf->state != CONFIG_STATE_NONE;
    if (!sf->side && (ic || state_key)) {
        rt_sanitize(clean, sizeof(clean), sf->label, glyph_cb, (void *)font_for(RT_14), NULL);
        text = clean;
    }
    const bool art = sf->present && sf->side && sf->art && !icon_src;
    if (art) {
        draw_art_side(root, sf, text, &art_dsc);
    } else if (state_key) {
        draw_state_key(root, sf, ic, text);
    } else if (ic && sf->side) {
        draw_icon_side(root, sf, ic, text);
    } else if (ic) {
        draw_icon_key(root, sf, ic, text);
    } else if (sf->present && sf->has_value) {
        draw_value(root, sf, text, icon_src != NULL);
    } else if (sf->present && sf->side && text[0]) {
        draw_side_text(root, sf, text, icon_src != NULL);
    } else if (sf->present && !sf->side && sf->label[0]) {
        const int w = sf->w - 2 * KEY_EDGE, h = sf->h - 2 * KEY_EDGE;
        const place_t at = { label_size(sf), text_rgb(sf), behind(sf, icon_src != NULL), KEY_EDGE, KEY_EDGE, w, h, sf->pos, .own = true };
        if (sf->notice || !put_long(sf, sf->label, &at)) {
            put_text(root, sf, sf->label, label_size(sf), sf->notice ? WORDS : NAME, KEY_EDGE, KEY_EDGE, w, h, sf->pos, icon_src != NULL);
        }
    }
    refresh();
    /* LVGL RGB565 is native little-endian: no byte swap needed. Crop to the surface width (row stride is KEY_STRIDE). */
    for (int y = 0; y < sf->h; y++) {
        memcpy(out + (size_t)y * sf->w, s_fb + (size_t)y * KEY_STRIDE, (size_t)sf->w * 2);
    }
    if (s_run.on) {
        if (draw_run(sf->h, run)) {
            render_run_copy(run, 0, out + (size_t)run->y * sf->w + run->x, sf->w);
        } else {
            sf->run = NULL;   /* at rest, cut to fit */
            sf->touched = false;
            goto again;
        }
    }
    if (run) {
        run->cut = s_run.cut;
    }
    lv_obj_clean(lv_display_get_screen_active(s_disp));   /* drop references to icon/font before they can be freed */
    lv_image_cache_drop(&dsc);
    if ((art || sf->art_size) && sf->art565) {
        lv_image_cache_drop(&art_dsc);
    }
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

/* REQ-0012: compose a key image from background, icon and label */
esp_err_t render_key(const config_key_t *k, uint16_t *out, render_run_t *run)
{
    if (!k || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    surface_t sf = {
        .w = KEY_W, .h = KEY_H, .present = k->present, .bg565 = k->bg565, .icon = k->icon, .label = k->label,
        .r = k->label_r, .g = k->label_g, .b = k->label_b, .size = k->label_size, .pos = k->label_pos,
        .ram_image = k->image565,
        .ir = k->icon_r, .ig = k->icon_g, .ib = k->icon_b, .state = k->state, .state_text = k->state_text, .dimmed = k->dimmed,
        .notice = k->notice,
    };
    return render_surface(&sf, out, run);
}

int render_face_art_size(const config_key_t *k, const render_face_t *f)
{
    return k->label[0] || (f->caption && f->caption[0]) ? KEY_ART_NAMED : RENDER_KEY_ART_MAX;
}

esp_err_t render_key_face(const config_key_t *k, const render_face_t *f, uint16_t *out, render_run_t *run)
{
    if (!k || !f || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    surface_t sf = {
        .w = KEY_W, .h = KEY_H, .present = true, .bg565 = f->has_bg ? f->bg565 : (k->present ? k->bg565 : 0), .icon = k->icon, .label = "",
        .r = f->has_fg ? f->fg[0] : k->label_r, .g = f->has_fg ? f->fg[1] : k->label_g, .b = f->has_fg ? f->fg[2] : k->label_b,
        .size = k->label_size, .pos = k->label_pos,
        .image = f->art ? NULL : f->image, .symbol = f->symbol,
        .art565 = f->art ? f->image : NULL, .art_size = f->art ? render_face_art_size(k, f) : 0,
        .caption = k->label[0] ? k->label : f->caption,   /* a label the user configured wins over the service's caption */
        .own = k->label[0] != 0, .name = f->name || k->label[0],
        .run = f->run && !k->label[0] ? f->caption : NULL,
    };
    return render_surface(&sf, out, run);
}

uint32_t render_key_face_sig(const config_key_t *k, const render_face_t *f)
{
    uint32_t h = render_key_sig(k);
    h = fnv(h, "F", 1);
    h = fnv(h, &f->sig, sizeof(f->sig));
    uint8_t t[10] = { f->art, f->run, f->name, f->image != NULL, f->has_fg, f->fg[0], f->fg[1], f->fg[2], f->has_bg, f->symbol != NULL };
    h = fnv(h, t, sizeof(t));
    h = fnv(h, &f->bg565, sizeof(f->bg565));
    if (f->symbol) {
        h = fnv(h, f->symbol, strlen(f->symbol));
    }
    h = fnv(h, "|", 1);
    if (f->caption) {
        h = fnv(h, f->caption, strlen(f->caption));
    }
    return h;
}

esp_err_t render_side(const config_knob_disp_t *d, uint16_t *out, render_run_t *run)
{
    if (!d || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    surface_t sf = {
        .w = LD_SIDE_W, .h = LD_SIDE_H, .present = d->present, .bg565 = d->bg565, .icon = d->icon, .label = d->label,
        .r = d->label_r, .g = d->label_g, .b = d->label_b, .size = d->label_size, .pos = d->label_pos,
        .has_value = d->has_value, .value = d->value, .vmin = d->vmin, .vmax = d->vmax, .bar = d->bar,
        .ram_image = d->image565, .side = true, .ir = d->icon_r, .ig = d->icon_g, .ib = d->icon_b, .base_label = d->base_label,
        .dimmed = d->dimmed, .choosing = d->choosing, .art = d->art, .art_tag = d->art_tag, .row = d->row, .art565 = d->art565,
        .run = d->run && d->run[0] ? d->run : NULL, .name = d->name,
    };
    return render_surface(&sf, out, run);
}

uint32_t render_side_sig(const config_knob_disp_t *d)
{
    uint32_t h = 2166136261u;
    uint32_t gen = __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE);
    h = fnv(h, &gen, sizeof(gen));
    h = fnv(h, "S", 1);   /* never equal to a key signature input */
    h = fnv(h, &d->present, 1);
    h = fnv(h, &d->bg565, sizeof(d->bg565));
    h = fnv(h, d->icon, strnlen(d->icon, sizeof(d->icon)));
    h = fnv(h, "|", 1);
    h = fnv(h, d->label, strnlen(d->label, sizeof(d->label)));
    uint8_t t[10] = { d->label_r, d->label_g, d->label_b, d->label_size, d->label_pos, d->bar, d->icon_r, d->icon_g, d->icon_b, d->dimmed };
    h = fnv(h, t, sizeof(t));
    h = fnv(h, "|", 1);
    h = fnv(h, d->base_label, strnlen(d->base_label, sizeof(d->base_label)));
    uint8_t has_img = d->image565 != NULL;
    h = fnv(h, &has_img, 1);
    if (has_img) {
        h = fnv(h, &d->image_gen, sizeof(d->image_gen));
    }
    const uint8_t art[6] = { d->name, d->choosing, d->art, d->art565 != NULL, d->art_tag, d->row };
    h = fnv(h, art, sizeof(art));
    if (d->art) {
        h = fnv(h, &d->art_gen, sizeof(d->art_gen));
    }
    if (d->run) {
        h = fnv(h, "R", 1);
        h = fnv(h, d->run, strlen(d->run));
    }
    h = fnv(h, &d->has_value, 1);
    if (d->has_value) {
        h = fnv(h, &d->value, sizeof(d->value));
        h = fnv(h, &d->vmin, sizeof(d->vmin));
        h = fnv(h, &d->vmax, sizeof(d->vmax));
    }
    return h;
}
