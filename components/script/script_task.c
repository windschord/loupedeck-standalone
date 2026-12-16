#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "actions.h"
#include "config.h"
#include "loupedeck.h"
#include "script.h"
#include "script_priv.h"
#include "script_vm.h"

static const char *TAG = "script";

/* ------------------------------------------------------------------ log ring buffer (spinlock: safe even if the script task is killed) */

#define LOG_ENTRIES 64
#define LOG_LEN     160

typedef struct {
    uint32_t seq;
    uint32_t t_ms;
    char msg[LOG_LEN];
} log_entry_t;

static log_entry_t *s_log;
static uint32_t s_log_seq;                 /* last used sequence number */
static portMUX_TYPE s_log_mux = portMUX_INITIALIZER_UNLOCKED;

void script_log_line(const char *line)
{
    ESP_LOGI(TAG, "%s", line);
    if (!s_log) {
        return;
    }
    portENTER_CRITICAL(&s_log_mux);
    uint32_t seq = ++s_log_seq;
    log_entry_t *e = &s_log[seq % LOG_ENTRIES];
    e->seq = seq;
    e->t_ms = (uint32_t)(esp_timer_get_time() / 1000);
    strlcpy(e->msg, line, sizeof(e->msg));
    portEXIT_CRITICAL(&s_log_mux);
}

void script_log(const char *fmt, ...)
{
    char b[LOG_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    script_log_line(b);
}

cJSON *script_log_json(uint32_t since)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "lines");
    uint32_t last = since;
    if (s_log) {
        portENTER_CRITICAL(&s_log_mux);
        uint32_t head = s_log_seq;
        portEXIT_CRITICAL(&s_log_mux);
        uint32_t first = head > LOG_ENTRIES ? head - LOG_ENTRIES + 1 : 1;
        if (since + 1 > first) {
            first = since + 1;
        }
        for (uint32_t s = first; s <= head; s++) {
            log_entry_t e;
            portENTER_CRITICAL(&s_log_mux);
            e = s_log[s % LOG_ENTRIES];
            portEXIT_CRITICAL(&s_log_mux);
            if (e.seq != s) {
                continue; /* overwritten meanwhile */
            }
            cJSON *o = cJSON_CreateObject();
            cJSON_AddNumberToObject(o, "seq", e.seq);
            cJSON_AddNumberToObject(o, "t", e.t_ms);
            cJSON_AddStringToObject(o, "msg", e.msg);
            cJSON_AddItemToArray(arr, o);
            last = s;
        }
        if (head > last) {
            last = head;
        }
    }
    cJSON_AddNumberToObject(root, "next", last);
    return root;
}

/* ------------------------------------------------------------------ state */

typedef enum { EV_RELOAD = 1, EV_CALL, EV_BUTTON, EV_KNOB, EV_KNOB_PRESS, EV_TOUCH, EV_PAGE } ev_type_t;
typedef struct {
    uint8_t type;
    int32_t a, b;
    cJSON *json;            /* EV_CALL: owned copy of the action */
} ev_t;

enum { H_BUTTON = 1, H_KNOB = 2, H_KNOB_PRESS = 4, H_TOUCH = 8, H_PAGE = 16, H_TICK = 32 };

#define QUEUE_LEN      32
#define BIT_RELOAD_DONE (1 << 0)

static QueueHandle_t s_q;
static EventGroupHandle_t s_eg;
static TaskHandle_t s_task;
static esp_timer_handle_t s_sup;
static volatile uint32_t s_has;               /* H_* bits: which on_* handlers the loaded script defines */
static volatile int s_tick_ms = CONFIG_LDP_SCRIPT_TICK_MS;
static volatile bool s_dirty;
static volatile uint32_t s_run_start_ms;      /* 0 = idle */
static volatile int s_native_depth;
static volatile bool s_autoload_ok = true;    /* cleared if main.be wedged the VM: do not boot-loop */
static bool s_loading_main;
static char s_reload_err[160];
static uint32_t s_drops;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

void script_mark_dirty(void) { s_dirty = true; }
void script_clear_dirty(void) { s_dirty = false; }
void script_set_tick_ms(int ms) { s_tick_ms = ms <= 0 ? 0 : (ms < 100 ? 100 : ms); }
void script_native_enter(void) { s_native_depth++; }
void script_native_leave(void) { s_native_depth--; }

static void post(const ev_t *ev)
{
    if (!s_q || xQueueSend(s_q, ev, 0) != pdTRUE) {
        if ((s_drops++ & 15) == 0) {
            ESP_LOGW(TAG, "script queue full, event dropped (%u dropped)", (unsigned)s_drops);
        }
        if (ev->json) {
            cJSON_Delete(ev->json);
        }
    }
}

void script_on_button(uint8_t button, bool pressed)
{
    if (s_has & H_BUTTON) {
        ev_t e = { .type = EV_BUTTON, .a = button, .b = pressed };
        post(&e);
    }
}

void script_on_knob(uint8_t knob_id, int delta)
{
    if (s_has & H_KNOB) {
        ev_t e = { .type = EV_KNOB, .a = knob_id, .b = delta };
        post(&e);
    }
}

void script_on_knob_press(uint8_t knob_id, bool pressed)
{
    if (s_has & H_KNOB_PRESS) {
        ev_t e = { .type = EV_KNOB_PRESS, .a = knob_id, .b = pressed };
        post(&e);
    }
}

void script_on_touch(int key, int phase)
{
    if (s_has & H_TOUCH) {
        ev_t e = { .type = EV_TOUCH, .a = key, .b = phase };
        post(&e);
    }
}

void script_on_page(int page_index)
{
    if (s_has & H_PAGE) {
        ev_t e = { .type = EV_PAGE, .a = page_index };
        post(&e);
    }
}

/* ------------------------------------------------------------------ script task */

static void refresh_handlers(void)
{
    uint32_t m = 0;
    m |= script_vm_has("on_button") ? H_BUTTON : 0;
    m |= script_vm_has("on_knob") ? H_KNOB : 0;
    m |= script_vm_has("on_knob_press") ? H_KNOB_PRESS : 0;
    m |= script_vm_has("on_touch") ? H_TOUCH : 0;
    m |= script_vm_has("on_page") ? H_PAGE : 0;
    m |= script_vm_has("on_tick") ? H_TICK : 0;
    s_has = m;
}

static void report(int r, const char *what, const char *err)
{
    if (r < 0) {
        script_log("ERROR in %s: %s", what, err);
    }
}

static void call(const char *fn, const script_arg_t *a, int n, bool required)
{
    char err[160] = "";
    int r = script_vm_call(fn, a, n, err, sizeof(err));
    if (r == 1 && required) {
        script_log("ERROR: function '%s' is not defined", fn);
    }
    report(r, fn, err);
}

static void do_reload(void)
{
    s_has = 0;
    s_reload_err[0] = 0;
    s_native_depth = 0;
    config_overlay_clear();
    script_set_tick_ms(CONFIG_LDP_SCRIPT_TICK_MS);
    if (!script_vm_open()) {
        strlcpy(s_reload_err, "cannot create Berry VM (out of memory)", sizeof(s_reload_err));
        script_log("ERROR: %s", s_reload_err);
        return;
    }
    char *src = NULL;
    size_t len = 0;
    if (script_store_read(SCRIPT_MAIN, &src, &len) != ESP_OK) {
        script_log("no %s/%s (script engine idle)", SCRIPT_DIR, SCRIPT_MAIN);
        return;
    }
    script_log("loading %s (%u bytes)", SCRIPT_MAIN, (unsigned)len);
    s_loading_main = true;
    s_run_start_ms = now_ms();
    int r = script_vm_run(SCRIPT_MAIN, src, len, s_reload_err, sizeof(s_reload_err));
    s_run_start_ms = 0;
    s_loading_main = false;
    free(src);
    if (r != 0) {
        script_log("ERROR loading %s: %s", SCRIPT_MAIN, s_reload_err);
        /* keep what was defined before the error: handlers defined so far stay usable */
    } else {
        script_log("%s loaded", SCRIPT_MAIN);
    }
    refresh_handlers();
    if (s_has & H_PAGE) {
        call("on_page", (script_arg_t[]){ { SA_INT, { .i = config_active_page() } } }, 1, false);
    }
}

static void action_args(const cJSON *act, script_arg_t *args, int *n, char strs[][64], int max)
{
    const cJSON *arr = cJSON_GetObjectItem(act, "args");
    const cJSON *it;
    *n = 0;
    cJSON_ArrayForEach(it, arr) {
        if (*n >= max) {
            break;
        }
        script_arg_t *a = &args[*n];
        a->t = SA_NIL;
        if (cJSON_IsNumber(it)) {
            double d = it->valuedouble;
            if (d == (double)(int64_t)d) {
                a->t = SA_INT;
                a->v.i = (int64_t)d;
            } else {
                a->t = SA_REAL;
                a->v.r = d;
            }
        } else if (cJSON_IsBool(it)) {
            a->t = SA_BOOL;
            a->v.b = cJSON_IsTrue(it);
        } else if (cJSON_IsString(it)) {
            a->t = SA_STR;
            strlcpy(strs[*n], it->valuestring, 64);
            a->v.s = strs[*n];
        } else if (cJSON_IsObject(it) || cJSON_IsArray(it)) {  /* passed as JSON text (use json.load) */
            char *t = cJSON_PrintUnformatted(it);
            a->t = SA_STR;
            strlcpy(strs[*n], t ? t : "", 64);
            a->v.s = strs[*n];
            free(t);
        }
        (*n)++;
    }
}

static void handle(const ev_t *ev)
{
    s_run_start_ms = now_ms();
    switch (ev->type) {
    case EV_RELOAD:
        do_reload();
        xEventGroupSetBits(s_eg, BIT_RELOAD_DONE);
        break;
    case EV_CALL: {
        const cJSON *fn = cJSON_GetObjectItem(ev->json, "fn");
        script_arg_t args[8];
        char strs[8][64];
        int n;
        action_args(ev->json, args, &n, strs, 8);
        if (cJSON_IsString(fn)) {
            call(fn->valuestring, args, n, true);
        }
        cJSON_Delete(ev->json);
        break;
    }
    case EV_BUTTON:
        call("on_button", (script_arg_t[]){ { SA_INT, { .i = ev->a } }, { SA_BOOL, { .b = (int)ev->b } } }, 2, false);
        break;
    case EV_KNOB:
        call("on_knob", (script_arg_t[]){ { SA_INT, { .i = ev->a } }, { SA_INT, { .i = ev->b } } }, 2, false);
        break;
    case EV_KNOB_PRESS:
        call("on_knob_press", (script_arg_t[]){ { SA_INT, { .i = ev->a } }, { SA_BOOL, { .b = (int)ev->b } } }, 2, false);
        break;
    case EV_TOUCH: {
        static const char *const kinds[] = { "start", "move", "end" };
        call("on_touch", (script_arg_t[]){ { SA_INT, { .i = ev->a } },
                                           { SA_STR, { .s = kinds[ev->b >= 0 && ev->b <= 2 ? ev->b : 0] } } }, 2, false);
        break;
    }
    case EV_PAGE: {
        char name[48];
        config_page_name((int)ev->a, name, sizeof(name));
        call("on_page", (script_arg_t[]){ { SA_STR, { .s = name } } }, 1, false);
        break;
    }
    default:
        break;
    }
    s_run_start_ms = 0;
    if (s_dirty) {   /* overlays changed by label/bg/button_color/brightness: redraw once per handler */
        s_dirty = false;
        config_request_redraw();
    }
}

static void script_task(void *arg)
{
    (void)arg;
    uint32_t next_tick = now_ms() + (uint32_t)(s_tick_ms ? s_tick_ms : 1000);
    for (;;) {
        TickType_t wait = portMAX_DELAY;
        bool tick_on = s_tick_ms > 0 && (s_has & H_TICK);
        if (tick_on) {
            int32_t rem = (int32_t)(next_tick - now_ms());
            wait = rem <= 0 ? 0 : pdMS_TO_TICKS((uint32_t)rem) + 1;
        }
        ev_t ev;
        if (xQueueReceive(s_q, &ev, wait) == pdTRUE) {
            handle(&ev);
        } else if (tick_on) {
            s_run_start_ms = now_ms();
            call("on_tick", NULL, 0, false);
            s_run_start_ms = 0;
            if (s_dirty) {
                s_dirty = false;
                config_request_redraw();
            }
            next_tick = now_ms() + (uint32_t)s_tick_ms;
        } else if (s_tick_ms > 0) {
            next_tick = now_ms() + (uint32_t)s_tick_ms;
        }
    }
}

static esp_err_t spawn_task(void)
{
    return xTaskCreate(script_task, "script", CONFIG_LDP_SCRIPT_TASK_STACK, NULL, 3, &s_task) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

/*
 * Supervisor. The VM heartbeat raises "timeout_error" in runaway scripts; this timer is the last resort for
 * the pathological case where a script swallows that exception forever (try/except inside a loop) or a
 * handler otherwise never returns. It kills the script task, abandons the (leaked) VM and starts a fresh task.
 * Only done while the task is not inside a native call, to avoid orphaning a mutex.
 */
static void supervisor_cb(void *arg)
{
    (void)arg;
    uint32_t st = s_run_start_ms;
    if (!st || s_native_depth > 0 || !s_task) {
        return;
    }
    /* The VM heartbeat has already raised timeout_error many times and the script keeps running: it swallows
     * the exception. (A healthy script that merely exceeds its budget once unwinds after the first raise.) */
    if (script_vm_timeouts() < 50 || (int32_t)(now_ms() - st) < (int32_t)CONFIG_LDP_SCRIPT_BUDGET_MS) {
        return;
    }
    script_log("ERROR: script did not stop (%u heartbeat timeouts); killing the script task and resetting the VM",
               (unsigned)script_vm_timeouts());
    TaskHandle_t t = s_task;
    s_task = NULL;
    vTaskDelete(t);
    script_vm_abandon();
    s_run_start_ms = 0;
    s_has = 0;
    if (s_loading_main) {
        s_autoload_ok = false;
        s_loading_main = false;
    }
    if (spawn_task() != ESP_OK) {
        ESP_LOGE(TAG, "cannot restart script task");
        return;
    }
    if (s_autoload_ok) {
        ev_t e = { .type = EV_RELOAD };
        post(&e);
    } else {
        script_log("main.be hung while loading: not auto-loading it again. Fix it and press reload.");
        script_vm_open();
    }
}

esp_err_t script_reload(char *err, size_t err_len, uint32_t timeout_ms)
{
    if (!s_q) {
        return ESP_ERR_INVALID_STATE;
    }
    s_autoload_ok = true;
    xEventGroupClearBits(s_eg, BIT_RELOAD_DONE);
    ev_t e = { .type = EV_RELOAD };
    if (xQueueSend(s_q, &e, pdMS_TO_TICKS(200)) != pdTRUE) {
        return ESP_ERR_NO_MEM;
    }
    if (!(xEventGroupWaitBits(s_eg, BIT_RELOAD_DONE, pdTRUE, pdFALSE, pdMS_TO_TICKS(timeout_ms)) & BIT_RELOAD_DONE)) {
        if (err && err_len) {
            strlcpy(err, "reload timed out (script busy)", err_len);
        }
        return ESP_ERR_TIMEOUT;
    }
    if (err && err_len) {
        strlcpy(err, s_reload_err, err_len);
    }
    return s_reload_err[0] ? ESP_FAIL : ESP_OK;
}

esp_err_t script_start(void)
{
    ev_t e = { .type = EV_RELOAD };
    return xQueueSend(s_q, &e, 0) == pdTRUE ? ESP_OK : ESP_ERR_NO_MEM;
}

/* ------------------------------------------------------------------ "script" action type */

static bool ident_ok(const char *s)
{
    if (!s || !(isalpha((unsigned char)s[0]) || s[0] == '_')) {
        return false;
    }
    for (; *s; s++) {
        if (!(isalnum((unsigned char)*s) || *s == '_')) {
            return false;
        }
    }
    return true;
}

static esp_err_t act_validate(const cJSON *a, char *err, size_t n)
{
    const cJSON *fn = cJSON_GetObjectItem(a, "fn");
    const cJSON *args = cJSON_GetObjectItem(a, "args");
    if (!cJSON_IsString(fn) || !ident_ok(fn->valuestring)) {
        strlcpy(err, "script: \"fn\" (global function name) required", n);
        return ESP_ERR_INVALID_ARG;
    }
    if (args && (!cJSON_IsArray(args) || cJSON_GetArraySize(args) > 8)) {
        strlcpy(err, "script: \"args\" must be an array (<= 8 items)", n);
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static esp_err_t act_execute(const cJSON *a)
{
    cJSON *copy = cJSON_Duplicate(a, true);
    if (!copy) {
        return ESP_ERR_NO_MEM;
    }
    ev_t e = { .type = EV_CALL, .json = copy };
    if (!s_q || xQueueSend(s_q, &e, 0) != pdTRUE) {
        cJSON_Delete(copy);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;   /* fire and forget: errors show up in /api/scripts/log */
}

static const action_type_t ACTION_TYPE_SCRIPT_BERRY = { .type = "script", .validate = act_validate, .execute = act_execute };

esp_err_t script_init(void)
{
    if (s_q) {
        return ESP_ERR_INVALID_STATE;
    }
    s_log = heap_caps_calloc(LOG_ENTRIES, sizeof(log_entry_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_log) {
        s_log = calloc(LOG_ENTRIES, sizeof(log_entry_t));
    }
    s_q = xQueueCreate(QUEUE_LEN, sizeof(ev_t));
    s_eg = xEventGroupCreate();
    if (!s_q || !s_eg) {
        return ESP_ERR_NO_MEM;
    }
    script_vm_set_host(&SCRIPT_ESP_HOST);
    script_vm_set_budget(CONFIG_LDP_SCRIPT_BUDGET_MS);
    esp_err_t err = actions_register(&ACTION_TYPE_SCRIPT_BERRY);   /* replaces the stub from act_script.c */
    if (err != ESP_OK) {
        return err;
    }
    err = spawn_task();
    if (err != ESP_OK) {
        return err;
    }
    const esp_timer_create_args_t ta = { .callback = supervisor_cb, .name = "script_sup" };
    if (esp_timer_create(&ta, &s_sup) == ESP_OK) {
        esp_timer_start_periodic(s_sup, 1000 * 1000);
    }
    return ESP_OK;
}
