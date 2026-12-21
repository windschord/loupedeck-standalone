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

static const char *TAG = "render";

#define KEY_W 90
#define KEY_H 90
#define KEY_STRIDE (KEY_W * 2)

static SemaphoreHandle_t s_lock;
static lv_display_t *s_disp;
static uint8_t *s_fb;                 /* LVGL FULL-mode draw buffer (RGB565, little-endian in memory) */
static uint32_t s_gen;             /* bumped by render_invalidate() */
static bool s_fonts_dirty = true;
static uint8_t *s_ttf_data;           /* whole TTF file, PSRAM */
static lv_font_t *s_ttf[3];

static volatile int s_font_state = RENDER_FONT_NONE;
static const char *volatile s_font_reason = "";

static const int s_px[3] = { 14, 20, 28 };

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
    for (int i = 0; i < 3; i++) {
        if (s_ttf[i]) {
            lv_tiny_ttf_destroy(s_ttf[i]);
            s_ttf[i] = NULL;
        }
    }
    heap_caps_free(s_ttf_data);
    s_ttf_data = NULL;
}

static const lv_font_t *builtin_font(int size)
{
    switch (size) {
    case CONFIG_LABEL_SMALL:  return &lv_font_montserrat_14;
    case CONFIG_LABEL_LARGE:  return &lv_font_montserrat_28;
    default:                  return &lv_font_montserrat_20;
    }
}

/* (Re)load /data/fonts/label.ttf if present. Caller holds s_lock and no LVGL object uses the fonts. */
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
    FILE *f = fopen(CONFIG_FONT_PATH, "rb");
    size_t n = f ? fread(s_ttf_data, 1, st.st_size, f) : 0;
    if (f) {
        fclose(f);
    }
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
    for (int i = 0; i < 3; i++) {
        s_ttf[i] = lv_tiny_ttf_create_data_ex(s_ttf_data, st.st_size, s_px[i], LV_FONT_KERNING_NONE, LV_TINY_TTF_CACHE_GLYPH_CNT);
        if (!s_ttf[i]) {
            free_fonts();
            font_failed("font rejected by TTF loader");
            return;
        }
        s_ttf[i]->fallback = builtin_font(i); /* glyphs missing from a subset font (e.g. symbols) */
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
    FILE *f = fopen(path, "rb");
    size_t n = f ? fread(data, 1, st.st_size, f) : 0;
    if (f) {
        fclose(f);
    }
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
            lv_font_t *font = lv_tiny_ttf_create_data_ex(data, st.st_size, s_px[0], LV_FONT_KERNING_NONE, LV_TINY_TTF_CACHE_GLYPH_CNT);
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
    uint8_t t[5] = { k->label_r, k->label_g, k->label_b, k->label_size, k->label_pos };
    return fnv(h, t, sizeof(t));
}

void render_invalidate(void)
{
    /* Font-dirty first, then the generation, both under s_lock: whoever observes the new generation
     * (render_key_sig, acquire) is guaranteed that render_key will reload the font before drawing. */
    s_font_state = RENDER_FONT_PENDING;
    if (s_lock && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_fonts_dirty = true;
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

/* REQ-0012: compose a key image from background, icon and label */
esp_err_t render_key(const config_key_t *k, uint16_t *out)
{
    if (!k || !out) {
        return ESP_ERR_INVALID_ARG;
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

    /* Icon: raw RGB565 LE, wrapped as an LVGL image descriptor (read-only, no copy). */
    uint8_t *icon = NULL;
    if (k->present && k->icon[0] && config_icon_name_valid(k->icon)) {
        char path[96];
        snprintf(path, sizeof(path), CONFIG_ICON_DIR "/%s", k->icon);
        FILE *f = fopen(path, "rb");
        if (f) {
            icon = heap_caps_malloc(CONFIG_ICON_BYTES, MALLOC_CAP_8BIT);
            size_t n = icon ? fread(icon, 1, CONFIG_ICON_BYTES, f) : 0;
            fclose(f);
            if (n != CONFIG_ICON_BYTES) {
                ESP_LOGW(TAG, "icon %s has %u bytes, expected %d", k->icon, (unsigned)n, CONFIG_ICON_BYTES);
                heap_caps_free(icon);
                icon = NULL;
            }
        } else {
            ESP_LOGW(TAG, "icon %s not found", k->icon);
        }
    }
    lv_image_dsc_t dsc = {
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = KEY_W, .h = KEY_H, .stride = KEY_STRIDE },
        .data_size = CONFIG_ICON_BYTES,
        .data = icon,
    };

    /*
     * `dsc` lives on the stack, so its address repeats between calls. If an LVGL image cache is ever enabled
     * (LV_CACHE_DEF_SIZE > 0) an entry keyed by that address would serve a stale icon: drop it before and after
     * every use (sdkconfig.defaults also pins the cache size to 0).
     */
    lv_image_cache_drop(&dsc);
    lv_obj_t *scr = lv_display_get_screen_active(s_disp);
    lv_obj_clean(scr);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(scr, k->present ? lv_color_make((k->bg565 >> 8) & 0xf8, (k->bg565 >> 3) & 0xfc, (k->bg565 << 3) & 0xf8)
                                              : lv_color_black(), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    if (icon) {
        lv_obj_t *img = lv_image_create(scr);
        lv_image_set_src(img, &dsc);
        lv_obj_set_pos(img, 0, 0);
    }
    if (k->present && k->label[0]) {
        int sz = k->label_size <= CONFIG_LABEL_LARGE ? k->label_size : CONFIG_LABEL_MEDIUM;
        lv_obj_t *lb = lv_label_create(scr);
        lv_obj_set_width(lb, KEY_W - 4);
        lv_label_set_long_mode(lb, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(lb, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(lb, s_ttf[sz] ? s_ttf[sz] : builtin_font(sz), 0);
        lv_obj_set_style_text_color(lb, lv_color_make(k->label_r, k->label_g, k->label_b), 0);
        if (icon) { /* keep text readable over artwork */
            lv_obj_set_style_bg_opa(lb, LV_OPA_40, 0);
            lv_obj_set_style_bg_color(lb, lv_color_black(), 0);
        }
        lv_label_set_text(lb, k->label);
        lv_align_t al = k->label_pos == CONFIG_LABEL_TOP ? LV_ALIGN_TOP_MID
                      : k->label_pos == CONFIG_LABEL_BOTTOM ? LV_ALIGN_BOTTOM_MID : LV_ALIGN_CENTER;
        lv_obj_align(lb, al, 0, k->label_pos == CONFIG_LABEL_TOP ? 2 : k->label_pos == CONFIG_LABEL_BOTTOM ? -2 : 0);
    }
    lv_obj_invalidate(scr); /* FULL mode: guarantee a full redraw even when nothing visibly changed */
    lv_refr_now(s_disp);
    memcpy(out, s_fb, KEY_H * KEY_STRIDE); /* LVGL RGB565 is native little-endian: no byte swap needed */
    lv_obj_clean(scr);                      /* drop references to icon/font before they can be freed */
    lv_image_cache_drop(&dsc);
    heap_caps_free(icon);
    xSemaphoreGive(s_lock);
    return ESP_OK;
}
