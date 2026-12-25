/*
 * The candidates on the keys (REQ-0048): while a knob is choosing a playlist or a song, the keys of the same page that are bound to that
 * service show the entries around the highlighted one, with their pictures. All other keys stay as they are, and work.
 *
 * The dial task (svc_task.c) publishes what each key shows; the UI task draws it and tells when it is on the screen; a press of a key means
 * what the user sees there, not what is on its way.
 *
 * To show the candidates in another place, change cand_keys() (which keys take part) or svc_cand_slot() in svc_core.c (which of them shows
 * which entry); nothing else knows about the arrangement.
 */
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "config.h"
#include "services_internal.h"

static const char *TAG = "svc_cand";

#define KEYS (CONFIG_MAX_KEY_INDEX + 1)
_Static_assert(SVC_IMGQ_KEY(KEYS) <= 32, "one bit per chooser");

typedef struct {
    uint32_t id;                   /* svc_cand_id(), 0 = the key shows no candidate */
    int idx;
    bool sel;                      /* the one that the knob would choose now */
    svc_item_t it;
} entry_t;
typedef struct {
    int page, knob;
    const svc_service_t *svc;      /* NULL = nothing is being chosen */
    entry_t e[KEYS];
} board_t;

static SemaphoreHandle_t s_mx;
static StaticSemaphore_t s_mx_buf;
static board_t *s_board;           /* PSRAM; under s_mx, written by the dial task */
static board_t *s_next;            /* PSRAM; dial task only */
static svc_keycand_t s_shown[KEYS];   /* what the user sees; under s_mx */
static svc_keycand_t s_draft[KEYS];   /* what is being drawn; UI task only */
static int s_nkeys;
static bool s_ask;                 /* dial task: the change is not on its way to the screen yet */

static uint64_t now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

void svc_cand_init(void)
{
    if (s_mx) {
        return;
    }
    s_board = heap_caps_calloc(1, sizeof(*s_board), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_next = heap_caps_calloc(1, sizeof(*s_next), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_board || !s_next) {
        ESP_LOGW(TAG, "no memory: candidates are only shown beside the knob");
        heap_caps_free(s_board);
        heap_caps_free(s_next);
        s_board = s_next = NULL;
        return;
    }
    s_mx = xSemaphoreCreateMutexStatic(&s_mx_buf);
}

void services_set_key_count(int n)
{
    __atomic_store_n(&s_nkeys, n < KEYS ? n : KEYS, __ATOMIC_RELAXED);
}

/* The keys of the page that show candidates of s, one bit each: those bound to one of its actions. */
static uint32_t cand_keys(const svc_service_t *s, int page)
{
    static struct { const svc_service_t *s; int page, n; uint32_t gen, keys; } c;   /* dial task only: the answer only changes with the config */
    const uint32_t gen = config_generation();   /* read before the config: a swap in between makes the answer look older */
    const int n = __atomic_load_n(&s_nkeys, __ATOMIC_RELAXED);
    if (c.s == s && c.page == page && c.n == n && c.gen == gen) {
        return c.keys;
    }
    uint32_t keys = 0;
    for (int i = 0; i < n; i++) {
        cJSON *a = config_dup_key_action(page, i);
        const cJSON *type = cJSON_GetObjectItem(a, "type");
        const cJSON *sv = cJSON_GetObjectItem(a, "service");
        if (cJSON_IsString(type) && !strcmp(type->valuestring, "service") && cJSON_IsString(sv) && !strcmp(sv->valuestring, s->id)) {
            keys |= 1u << i;
        }
        cJSON_Delete(a);
    }
    c.s = s;
    c.page = page;
    c.n = n;
    c.gen = gen;
    c.keys = keys;
    return keys;
}

static void publish(void)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    const bool changed = memcmp(s_board, s_next, sizeof(*s_board)) != 0;
    if (changed) {
        memcpy(s_board, s_next, sizeof(*s_board));
    }
    xSemaphoreGive(s_mx);
    s_ask = s_ask || changed;
    svc_cand_retry();
}

bool svc_cand_retry(void)
{
    if (s_ask && config_request_redraw() == ESP_OK) {
        s_ask = false;
    }
    return s_ask;
}

void svc_cand_hide(void)
{
    if (!s_mx || !s_next->svc) {
        return;
    }
    memset(s_next, 0, sizeof(*s_next));
    publish();
}

void svc_cand_show(const svc_service_t *s, int page, int knob, const svc_mode_t *m, const cJSON *cfg, int around, int cand)
{
    if (!s_mx) {
        return;
    }
    memset(s_next, 0, sizeof(*s_next));   /* also the bytes between the members: publish() compares them all */
    s_next->svc = s;
    s_next->page = page;
    s_next->knob = knob;
    const int key = SVC_DIAL_KEY(page, knob);
    const int count = s->dial_count(s, key, m, cfg);
    const uint32_t keys = cand_keys(s, page);
    const int slots = __builtin_popcount(keys);
    int slot = 0;
    for (int i = 0; i < KEYS; i++) {
        if (!(keys >> i & 1)) {
            continue;
        }
        entry_t *e = &s_next->e[i];
        const int idx = svc_cand_slot(slot++, slots, around >= 0 && around < count ? around : cand, count);
        if (idx < 0) {
            continue;
        }
        if (!s->dial_item(s, key, m, cfg, idx, &e->it)) {   /* the list became shorter just now: the next change shows it */
            memset(e, 0, sizeof(*e));
            continue;
        }
        e->id = svc_cand_id(&e->it);
        e->idx = idx;
        e->sel = idx == cand;
    }
    publish();
}

/* ---------------------------------------------------------------- UI task / event task */

static uint32_t mix(uint32_t h, const char *s)
{
    for (; *s; s++) {
        h = (h ^ (uint8_t)*s) * 16777619u;
    }
    return (h ^ 0xffu) * 16777619u;
}

bool services_key_cand(int idx, uint16_t *work, uint16_t *art, svc_face_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_mx || idx < 0 || idx >= KEYS) {
        return false;
    }
    const int page = config_active_page();
    const bool covered = services_vpage_active();
    static entry_t e;              /* UI task only; not on its stack */
    xSemaphoreTake(s_mx, portMAX_DELAY);
    const svc_service_t *s = s_board->page == page && !covered ? s_board->svc : NULL;
    e = s_board->e[idx];
    const bool shown = s && e.id;
    s_draft[idx] = (svc_keycand_t){ page, s_board->knob, e.idx, shown ? e.id : 0, 0 };
    xSemaphoreGive(s_mx);
    if (!shown || !svc_img_url_ok(e.it.art_url)) {
        svc_image_chosen(SVC_IMGQ_KEY(idx));
    }
    if (!shown) {
        return false;
    }
    out->card = true;
    out->framed = e.sel;
    out->has_bg = true;            /* black, white text: readable whatever colours the key has of its own */
    out->has_fg = true;
    out->fg[0] = out->fg[1] = out->fg[2] = 0xFF;
    svc_utf8_copy(out->caption, sizeof(out->caption), e.it.name);
    if (svc_img_url_ok(e.it.art_url)) {
        out->has_image = svc_image_get_choosing(s, e.it.art_url, work, SVC_IMGQ_KEY(idx)) &&
                         svc_img_fit_rgb565(work, SVC_FACE_W, SVC_FACE_H, art, SVC_CARD_ART, SVC_CARD_ART);
    }
    if (out->has_image) {
        svc_img_round_rgb565(art, SVC_CARD_ART, SVC_CARD_ART, SVC_SIDE_ART_RADIUS, out->bg565);
    }
    out->sig = mix(mix(2166136261u, e.it.art_url), out->caption);
    return true;
}

void services_keys_shown(uint32_t keys)
{
    if (!s_mx) {
        return;
    }
    const uint64_t now = now_ms();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    for (int i = 0; i < KEYS; i++) {
        if (keys >> i & 1) {
            svc_keycand_shown(&s_shown[i], &s_draft[i], now);
        }
    }
    xSemaphoreGive(s_mx);
}

bool services_key_cand_touch(int idx)
{
    if (!s_mx || idx < 0 || idx >= KEYS) {
        return false;
    }
    const int page = config_active_page();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    const svc_keycand_t k = s_shown[idx];
    xSemaphoreGive(s_mx);
    const svc_touch_t t = svc_keycand_touch(&k, page, now_ms());
    if (t == SVC_TOUCH_PICK) {
        svc_task_pick(k.page, k.knob, k.idx, k.id);
    }
    return t != SVC_TOUCH_OWN;
}
