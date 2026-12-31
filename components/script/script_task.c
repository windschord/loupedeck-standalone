#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs_keep.h"
#include "actions.h"
#include "config.h"
#include "crashlog.h"
#include "loupedeck.h"
#include "script.h"
#include "script_alloc.h"
#include "script_logbuf.h"
#include "script_priv.h"
#include "script_safe.h"
#include "script_vm.h"

static const char *TAG = "script";

#define SCRIPT_STACK_RESERVE 8192   /* allocator refuses memory once less than this is left of the task stack */

/* ------------------------------------------------------------------ log ring buffer (spinlock; ring logic in script_logbuf.c) */

static script_logbuf_t s_lb;
static portMUX_TYPE s_log_mux = portMUX_INITIALIZER_UNLOCKED;

void script_log_line(const char *line)
{
    ESP_LOGI(TAG, "%s", line);
    if (!s_lb.e) {
        return;
    }
    uint32_t t = (uint32_t)(esp_timer_get_time() / 1000);
    portENTER_CRITICAL(&s_log_mux);
    script_logbuf_push(&s_lb, t, line);
    portEXIT_CRITICAL(&s_log_mux);
    crashlog_log(t, line);
}

void script_log(const char *fmt, ...)
{
    char b[SCRIPT_LOG_LEN];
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
    uint32_t last = 0;
    if (s_lb.e) {
        portENTER_CRITICAL(&s_log_mux);
        uint32_t head = s_lb.seq;
        uint32_t first = script_logbuf_first(&s_lb, since);
        portEXIT_CRITICAL(&s_log_mux);
        for (uint32_t q = first; q <= head; q++) {
            script_log_entry_t e;
            portENTER_CRITICAL(&s_log_mux);
            bool ok = script_logbuf_get(&s_lb, q, &e);
            portEXIT_CRITICAL(&s_log_mux);
            if (!ok) {
                continue; /* overwritten meanwhile */
            }
            cJSON *o = cJSON_CreateObject();
            cJSON_AddNumberToObject(o, "seq", e.seq);
            cJSON_AddNumberToObject(o, "t", e.t_ms);
            cJSON_AddStringToObject(o, "msg", e.msg);
            cJSON_AddItemToArray(arr, o);
        }
        last = head;   /* a client from before a restart (since > head) gets the new head, not its stale value back */
    }
    cJSON_AddNumberToObject(root, "next", last);
    cJSON_AddBoolToObject(root, "safe_mode", script_safe_mode());
    return root;
}

/* ------------------------------------------------------------------ state */

typedef enum { EV_RELOAD = 1, EV_CALL, EV_BUTTON, EV_KNOB, EV_KNOB_PRESS, EV_TOUCH, EV_PAGE } ev_type_t;
/* A caller of script_action_test() waits for the result of one EV_CALL. Shared by the caller and the script task
 * (refs == 2): whoever lets go last frees it, so a caller that gave up after its timeout leaves nothing dangling. */
typedef struct {
    SemaphoreHandle_t done;
    esp_err_t result;
    char err[96];
    int refs;
} call_wait_t;

typedef struct {
    uint8_t type;
    int32_t a, b;           /* EV_RELOAD: a = RELOAD_*, b = request generation (0 = boot) */
    char name[48];          /* EV_PAGE: page name, captured together with the index a */
    cJSON *json;            /* EV_CALL: owned copy of the action */
    call_wait_t *wait;      /* EV_CALL from script_action_test(), else NULL */
} ev_t;

static void wait_release(call_wait_t *w)
{
    if (w && __atomic_sub_fetch(&w->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        vSemaphoreDelete(w->done);
        free(w);
    }
}

enum { RELOAD_BOOT = 0, RELOAD_USER, RELOAD_STOP /* see stop_if_wanted() */ };
enum { H_BUTTON = 1, H_KNOB = 2, H_KNOB_PRESS = 4, H_TOUCH = 8, H_PAGE = 16, H_TICK = 32 };

#define QUEUE_LEN      32
#define BIT_RELOAD_DONE (1 << 0)

static QueueHandle_t s_q;
static volatile bool s_ready;                 /* script_init() succeeded: queue, task and VM exist. False: scripting is unavailable (every entry point is a no-op / error) */
static EventGroupHandle_t s_eg;
static TaskHandle_t s_task;
static esp_timer_handle_t s_sup;
static volatile uint32_t s_has;               /* H_* bits: which on_* handlers the loaded script defines */
static volatile int s_tick_ms = CONFIG_LDP_SCRIPT_TICK_MS;
static volatile bool s_dirty;
static volatile bool s_clear_pending;         /* overlays were cleared but CONFIG_EVT_OVERLAY_CLEARED was not delivered: re-post only the event */
static volatile uint32_t s_run_start_ms;      /* 0 = idle */
static volatile int s_native_depth;
static bool s_loading_main;
static uint32_t s_main_hash;                  /* of the main.be that was loaded */
static bool s_vm_lost;                        /* the last call had to be stopped hard: VM discarded */
static script_streak_t s_streak;              /* consecutive hard stops (see script_safe.h) */
static char s_reload_err[160];
static uint32_t s_drops;
static bool s_recovering;                     /* recover_vm() is re-running main.be / on_page: not a user event */
/* reload requests: each script_reload() gets a generation; the script task publishes the generation it finished with
 * its result, and a request whose waiter gave up is cancelled so that it cannot run (and lift safe mode) later */
static portMUX_TYPE s_rl_mux = portMUX_INITIALIZER_UNLOCKED;
static script_rl_t s_rl;                      /* bookkeeping, guarded by s_rl_mux (done_gen) / s_rl_lock (req_gen) */
static char s_rl_done_err[160];               /* guarded by s_rl_mux */
static SemaphoreHandle_t s_rl_lock;           /* one script_reload() at a time */

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* ------------------------------------------------------------------ safe mode */

#define NVS_NS        "script"
#define NVS_KEY_SAFE  "safe"

static RTC_NOINIT_ATTR script_safe_rtc_t s_rtc;   /* "script code was running" marker, survives panic/WDT resets */
static volatile bool s_safe;                       /* this boot: main.be is not auto-loaded */
/* Serializes every change of the safe-mode state (NVS flag + s_safe + RTC marker) between safe_enter() (script task,
 * supervisor timer, boot) and script_safe_mode_clear() (Web UI): otherwise a clear and an enter interleave and leave
 * RAM and NVS disagreeing. Created first thing in script_init(). */
static StaticSemaphore_t s_safe_mtx_buf;
static SemaphoreHandle_t s_safe_mtx;

static bool safe_lock(void)
{
    return s_safe_mtx && xSemaphoreTake(s_safe_mtx, pdMS_TO_TICKS(5000)) == pdTRUE;
}

static void safe_unlock(bool locked)
{
    if (locked) {
        xSemaphoreGive(s_safe_mtx);
    }
}

static bool nvs_safe_get(void)
{
    uint8_t v = 0;
    return nvs_keep_get(NVS_NS, NVS_KEY_SAFE, NVS_KEEP_U8, &v, NULL) == ESP_OK && v != 0;
}

static esp_err_t nvs_safe_set(bool on)
{
    const uint8_t v = on ? 1 : 0;
    const nvs_keep_item_t item = { .ns = NVS_NS, .key = NVS_KEY_SAFE, .kind = NVS_KEEP_U8, .value = &v };
    /* Entering is wanted even if it is only half saved, and must not wait long. A refused clear must not count after a restart: the
     * script would run again. */
    return on ? nvs_keep_put(&item, 500) : nvs_keep_save(&item, 1);
}

static script_boot_kind_t boot_kind(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
        return SCRIPT_BOOT_CRASH;
    case ESP_RST_POWERON:
    case ESP_RST_UNKNOWN:
        return SCRIPT_BOOT_COLD;
    default:
        return SCRIPT_BOOT_OTHER;
    }
}

bool script_safe_mode(void) { return s_safe; }
bool script_available(void) { return s_ready; }

/* REQ-0016 */
void script_check_previous_run(void)
{
    if (script_safe_on_boot(&s_rtc, boot_kind()) && nvs_safe_set(true) != ESP_OK) {
        script_safe_force_next_boot(&s_rtc);
    }
}

/* Enter/clear ordering (gen/active counters, lock-free fallback so the reboot path never blocks, consistency argument)
 * lives in script_safe.c/.h where it is host-tested with every interleaving. This file only supplies the real setters. */
static script_safe_ctl_t s_safe_ctl;   /* .latch: a restart into safe mode is committed (supervisor path): clear refuses */

static int  op_nvs(void *c, bool on)
{
    (void)c;
    esp_err_t e = nvs_safe_set(on);
    if (e != ESP_OK && on) {
        ESP_LOGE(TAG, "safe mode flag not stored in NVS (%s): using the RTC marker for the next boot", esp_err_to_name(e));
        /* also in the log of the script tab; the marker carries it over a restart, but not over a power cycle */
        script_log("ERROR: safe mode could not be saved (%s): it ends when the power is turned off", esp_err_to_name(e));
    }
    return (int)e;
}
static void op_ram(void *c, bool on) { (void)c; s_safe = on; }
static void op_rtc(void *c, bool on)
{
    (void)c;
    if (on) {
        script_safe_force_next_boot(&s_rtc);
    } else {
        s_rtc.crashes = 0;
        s_rtc.force_safe = 0;
    }
}
static void op_rtc_commit(void *c) { (void)c; script_safe_commit_next_boot(&s_rtc); }
static bool op_lock(void *c) { (void)c; return safe_lock(); }
static void op_unlock(void *c) { (void)c; safe_unlock(true); }
static const script_safe_ops_t s_safe_ops = { NULL, op_nvs, op_ram, op_rtc, op_lock, op_unlock, op_rtc_commit, NULL };

/* Persistently enter safe mode (also used before a deliberate esp_restart()). If NVS refuses the write, the RTC
 * marker still carries it over a software restart (a power cycle then starts normally -- nothing more can be done). */
static void safe_enter(const char *why, const char *what)
{
    ESP_LOGE(TAG, "SAFE MODE: %s", why);
    script_safe_ctl_enter(&s_safe_ctl, &s_safe_ops);
    if (s_ready) {
        /* during script_init() the crash that led here is recorded already */
        char src[24];
        int line = script_vm_abort_place(src, sizeof(src));
        crashlog_hang(why, what, src, line);
    }
}

/* safe_enter() for a path that restarts the device right afterwards. The latch is set BEFORE the state is written: a
 * Web UI clear can no longer slip in between "NVS+RTC written" and esp_restart() and wipe the quarantine. */
static void safe_enter_commit_reboot(const char *why)
{
    ESP_LOGE(TAG, "SAFE MODE: %s", why);
    crashlog_stuck(why, s_task);
    script_safe_ctl_commit_reboot(&s_safe_ctl, &s_safe_ops);   /* latch + RTC commit marker first, then enter */
}

/* REQ-0016: clear safe mode */
/* Leaves safe mode only if that is stored: a failed NVS write keeps safe mode (state == what the next boot will do). */
esp_err_t script_safe_mode_clear(void)
{
    int nerr = 0;
    switch (script_safe_ctl_clear(&s_safe_ctl, &s_safe_ops, &nerr)) {
    case SCRIPT_CLEAR_OK:
        script_log("safe mode cleared (main.be will load on the next reload / boot)");
        return ESP_OK;
    case SCRIPT_CLEAR_REBOOT:
        script_log("ERROR: safe mode not cleared: the device is restarting into safe mode");
        return ESP_ERR_INVALID_STATE;   /* restart committed: clear after it */
    case SCRIPT_CLEAR_REFUSED:
        script_log("ERROR: safe mode not cleared: it is being entered right now (no restart)");
        return ESP_ERR_NOT_FINISHED;    /* raced with an enter, no restart: retry */
    case SCRIPT_CLEAR_BUSY:
        script_log("ERROR: safe mode not cleared: state is busy");
        return ESP_ERR_TIMEOUT;   /* nothing changed: still in safe mode */
    case SCRIPT_CLEAR_NVS:
        script_log("ERROR: safe mode not cleared: NVS write failed (%s)", esp_err_to_name((esp_err_t)nerr));
        return ESP_FAIL;        /* not nerr: it could be one of the numbers above */
    default:
        script_log("ERROR: safe mode not cleared: it was entered again meanwhile (no restart)");
        return ESP_ERR_NOT_FINISHED;
    }
}

const char *script_safe_mode_clear_error(esp_err_t e)
{
    switch (e) {
    case ESP_ERR_INVALID_STATE: /* it starts in safe mode */
        return "再起動の途中のため、セーフモードを終えられませんでした。再起動した後に、もう一度再読込してください。";
    case ESP_ERR_NOT_FINISHED:      /* it was entered at the same moment */
    case ESP_ERR_TIMEOUT:
        return "セーフモードを終えられませんでした。もう一度再読込してください。";
    default:
        return "セーフモードの終了を保存できませんでした。" NVS_KEEP_ADVICE;
    }
}

/* Brackets every stretch of script code: if the chip panics or a watchdog fires in between, the next boot knows. */
static void exec_begin(const char *handler)
{
    crashlog_script(s_main_hash, script_alloc_used());
    crashlog_handler(handler);
    s_run_start_ms = now_ms();
    script_safe_set_running(&s_rtc, true);
}

static void exec_end(void)
{
    script_safe_set_running(&s_rtc, false);
    crashlog_handler(NULL);
    s_run_start_ms = 0;
}


void script_mark_dirty(void) { s_dirty = true; }
void script_clear_dirty(void) { s_dirty = false; }
void script_set_tick_ms(int ms) { s_tick_ms = ms <= 0 ? 0 : (ms < 100 ? 100 : ms); }
/* REQ-0030: a crash inside a native call can then be traced to the script line */
void script_native_enter(const char *name)
{
    s_native_depth++;
    char src[24];
    int line = script_vm_caller(src, sizeof(src));
    crashlog_native(name, line ? src : NULL, line);
}

void script_native_leave(void)
{
    s_native_depth--;
    crashlog_native(NULL, NULL, 0);
}

static void post(const ev_t *ev)
{
    if (!s_ready) {
        if (ev->json) {
            cJSON_Delete(ev->json);
        }
        return;   /* scripting unavailable: input events are simply not forwarded */
    }
    if (xQueueSend(s_q, ev, 0) != pdTRUE) {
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

void script_on_page(const char *name, int page_index)
{
    if (s_has & H_PAGE) {
        ev_t e = { .type = EV_PAGE, .a = page_index };
        strlcpy(e.name, name ? name : "", sizeof(e.name));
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

static void do_reload(bool autoload_allowed);

/* A script ignored its time budget (swallowed timeout_error) and the VM had to be thrown away. */
static void vm_lost(const char *what, const char *err)
{
    s_has = 0;
    s_vm_lost = true;
    script_streak_abort(&s_streak, what);
    char src[24];
    int line = script_vm_abort_place(src, sizeof(src));
    char at[48] = "";
    if (line) {
        snprintf(at, sizeof(at), " at %s:%d", src, line);
    }
    script_log("ERROR: %s was stopped%s: %s (script state is lost)", what, at, err);
}

/* The redraw request is a non-blocking event post that fails when the event queue is full. s_dirty is only cleared
 * once the request is out; otherwise it stays set and the task loop retries shortly. */
static void flush_dirty(void)
{
    if (s_clear_pending) {   /* never re-clears: that would wipe overlays the script has set since */
        if (config_overlay_notify_cleared() == ESP_OK) {
            s_clear_pending = false;
            s_dirty = false;   /* the CLEARED event redraws everything too */
        }
    }
    if (s_dirty) {
        s_dirty = false;
        if (config_request_redraw() != ESP_OK) {
            s_dirty = true;
        }
    }
}

static void report(int r, const char *what, const char *err)
{
    if (r == SCRIPT_VM_ABORTED) {
        vm_lost(what, err);
    } else if (r < 0) {
        script_log("ERROR in %s: %s", what, err);
    } else if (!s_recovering) {
        /* only the handler that was stopped, returning normally later, ends the streak (script_safe.h): neither the
         * on_page that recover_vm() itself triggers nor an unrelated on_tick may hide a script that hangs on every
         * knob turn */
        script_streak_ok(&s_streak, what);
    }
}

/* Result and error text of the last call(), for script_action_test() */
static char s_call_err[96];

static int call(const char *fn, const script_arg_t *a, int n, bool required)
{
    char err[160] = "";
    int r = script_vm_call(fn, a, n, err, sizeof(err));
    s_call_err[0] = 0;
    if (r == 1) {
        snprintf(s_call_err, sizeof(s_call_err), "function '%s' is not defined", fn);
        if (required) {
            script_log("ERROR: function '%s' is not defined", fn);
        }
    } else if (r != 0) {
        strlcpy(s_call_err, err, sizeof(s_call_err));
    }
    report(r, fn, err);
    return r;
}

static bool stop_if_wanted(void);

/* After a hard stop: bring the engine back. A hang while loading main.be, or two hard stops in a row, is treated
 * like a crash (safe mode, persisted) instead of looping reload -> hang -> reload. */
static void recover_vm(void)
{
    s_vm_lost = false;
    if (stop_if_wanted()) {     /* script_stop() was waiting for this handler: what is left on the card must not start */
        return;
    }
    if (s_streak.count >= 2) {
        safe_enter("the script hung repeatedly", s_streak.what);
    }
    if (s_safe) {
        script_vm_open();
        script_log("script engine idle (safe mode): fix the script, then POST /api/scripts/reload");
        return;
    }
    s_recovering = true;
    do_reload(true);
    s_recovering = false;
    if (s_vm_lost) {   /* the fresh load hung again (e.g. in on_page): give up instead of looping */
        s_vm_lost = false;
        safe_enter("the script hung again right after a restart", s_streak.what);
        script_vm_open();
    }
}

/* End the running script: overlays gone, empty VM. */
static bool fresh_vm(void)
{
    s_has = 0;
    s_reload_err[0] = 0;
    s_native_depth = 0;
    if (config_overlay_clear() != ESP_OK) {
        s_clear_pending = true;   /* overlays are gone but the event was not delivered: flush_dirty() re-posts just the event */
    }
    script_set_tick_ms(CONFIG_LDP_SCRIPT_TICK_MS);
    script_data_new_vm();       /* before main.be is read: if it is deleted from here on, ld.save() is refused again */
    if (!script_vm_open()) {
        strlcpy(s_reload_err, "cannot create Berry VM (out of memory)", sizeof(s_reload_err));
        script_log("ERROR: %s", s_reload_err);
        return false;
    }
    return true;
}

/* script_stop(): before the next event is handled, whatever became of its own. Loads nothing and leaves safe mode alone: deleting the scripts
 * is not a wish to run one. */
static bool stop_if_wanted(void)
{
    portENTER_CRITICAL(&s_rl_mux);
    const bool stop = script_rl_take_stop(&s_rl);
    portEXIT_CRITICAL(&s_rl_mux);
    if (stop) {
        s_streak.count = 0;
        (void)fresh_vm();       /* without memory for an empty VM the old one is closed all the same */
        script_log("scripts stopped: the data on the SD card was deleted");
    }
    return stop;
}

static void do_reload(bool autoload_allowed)
{
    if (!fresh_vm()) {
        return;
    }
    if (!autoload_allowed) {
        script_log("SAFE MODE: %s/%s was not loaded because the previous run crashed while running scripts. "
                   "Fix or delete the script, then reload (POST /api/scripts/reload) or POST /api/scripts/safe_mode/clear.",
                   SCRIPT_DIR, SCRIPT_MAIN);
        return;
    }
    char *src = NULL;
    size_t len = 0;
    esp_err_t rd = script_store_read(SCRIPT_MAIN, &src, &len);
#ifdef CONFIG_LDP_TEST_DEFAULTS
    {
        extern const char test_main_be_start[] asm("_binary_main_be_start");
        extern const char test_main_be_end[] asm("_binary_main_be_end");
        size_t tlen = (size_t)(test_main_be_end - test_main_be_start);
        while (tlen > 0 && test_main_be_start[tlen - 1] == '\0') {
            tlen--;   /* EMBED_TXTFILES appends a NUL */
        }
        /* test build: seed the hardware-test script once, then load it as usual. An existing main.be is never replaced, not even
         * by a newer version of the test script: the user may have changed it. */
        if (rd == ESP_ERR_NOT_FOUND) {
            esp_err_t e = script_store_seed(SCRIPT_MAIN, test_main_be_start, tlen);
            if (e == ESP_OK) {
                ESP_LOGI(TAG, "seeded hardware-test script %s/%s (LDP_TEST_DEFAULTS)", SCRIPT_DIR, SCRIPT_MAIN);
                rd = script_store_read(SCRIPT_MAIN, &src, &len);
            } else {
                ESP_LOGW(TAG, "could not seed hardware-test script: %s", esp_err_to_name(e));
            }
        }
    }
#endif
    if (rd == ESP_ERR_NOT_FOUND) {   /* no file: a deliberate "no script" */
        script_log("no %s/%s (script engine idle)", SCRIPT_DIR, SCRIPT_MAIN);
        return;
    }
    if (rd != ESP_OK) {              /* the file is there but cannot be used: that is a failure, not an idle engine */
        snprintf(s_reload_err, sizeof(s_reload_err), "cannot read %s: %s", SCRIPT_MAIN,
                 rd == ESP_ERR_INVALID_SIZE ? "larger than the script size limit" : esp_err_to_name(rd));
        script_log("ERROR: %s (script engine idle)", s_reload_err);
        return;
    }
    script_log("loading %s (%u bytes)", SCRIPT_MAIN, (unsigned)len);
    s_loading_main = true;
    s_main_hash = crash_fnv(src, len);
    exec_begin("(loading main.be)");
    int r = script_vm_run(SCRIPT_MAIN, src, len, s_reload_err, sizeof(s_reload_err));
    exec_end();
    s_loading_main = false;
    free(src);
    if (r == SCRIPT_VM_ABORTED) {
        char at[24];
        int line = script_vm_abort_place(at, sizeof(at));
        script_log("ERROR loading %s: %s (at %s:%d)", SCRIPT_MAIN, s_reload_err, at, line);
        s_has = 0;
        safe_enter("main.be did not stop while loading", "(loading main.be)");
        script_vm_open();
        script_log("%s hung while loading: it will not be loaded automatically again. Fix it, then reload.", SCRIPT_MAIN);
        return;
    }
    if (r != 0) {
        script_log("ERROR loading %s: %s", SCRIPT_MAIN, s_reload_err);
        /* keep what was defined before the error: handlers defined so far stay usable */
    } else {
        script_log("%s loaded", SCRIPT_MAIN);
    }
    exec_begin("(handler lookup)");
    refresh_handlers();
    exec_end();
    if (!script_vm_is_open()) {
        vm_lost("handler lookup", "the VM was discarded");
        return;
    }
    if (s_has & H_PAGE) {
        char name[48];
        int idx = config_active_page_info(name, sizeof(name));
        exec_begin("on_page");
        int pr = call("on_page", (script_arg_t[]){ { SA_STR, { .s = name } }, { SA_INT, { .i = idx } } }, 2, false);
        exec_end();
        if (pr == SCRIPT_VM_ABORTED && !s_reload_err[0]) {
            /* the VM is gone: the reload must not report success (recover_vm() brings the engine back afterwards) */
            strlcpy(s_reload_err, "on_page did not stop after its time budget; the VM was discarded", sizeof(s_reload_err));
        }
    }
}

/*
 * Converts the "args" array of a script action. Strings (and objects/arrays, as JSON text) are heap copies owned by
 * `owned`, so nothing is truncated; the caller free()s owned[0..*n_owned). False if memory ran out.
 */
static bool action_args(const cJSON *act, script_arg_t *args, int *n, char **owned, int *n_owned, int max)
{
    const cJSON *arr = cJSON_GetObjectItem(act, "args");
    const cJSON *it;
    *n = 0;
    *n_owned = 0;
    cJSON_ArrayForEach(it, arr) {
        if (*n >= max) {
            break;
        }
        script_arg_t *a = &args[*n];
        a->t = SA_NIL;
        if (cJSON_IsNumber(it)) {
            double d = it->valuedouble;
            if (d >= -9.0e15 && d <= 9.0e15 && d == (double)(int64_t)d) {
                a->t = SA_INT;
                a->v.i = (int64_t)d;
            } else {
                a->t = SA_REAL;
                a->v.r = d;
            }
        } else if (cJSON_IsBool(it)) {
            a->t = SA_BOOL;
            a->v.b = cJSON_IsTrue(it);
        } else if (cJSON_IsString(it) || cJSON_IsObject(it) || cJSON_IsArray(it)) {
            /* objects/arrays are passed as JSON text (use json.load) */
            char *t = cJSON_IsString(it) ? strdup(it->valuestring) : cJSON_PrintUnformatted(it);
            if (!t) {
                return false;
            }
            owned[(*n_owned)++] = t;
            a->t = SA_STR;
            a->v.s = t;
        }
        (*n)++;
    }
    return true;
}

static void handle(const ev_t *ev)
{
    switch (ev->type) {
    case EV_RELOAD:
        /* RELOAD_USER runs main.be even in safe mode and ends safe mode (if it crashes again, the next boot detects that and
         * re-enters it). RELOAD_STOP only answers its waiter: stop_if_wanted() has run. */
        if (!script_rl_should_run(&s_rl, (uint32_t)ev->b)) {
            if (ev->a != RELOAD_STOP) {
                script_log("reload request dropped: its caller had already given up");
            }
            break;
        }
        if (ev->a == RELOAD_USER) {
            s_streak.count = 0;   /* a deliberate reload starts over */
        }
        if (ev->a != RELOAD_STOP) {
            const esp_err_t cleared = ev->a == RELOAD_USER && s_safe ? script_safe_mode_clear() : ESP_OK;
            if (cleared != ESP_OK) {    /* main.be is not loaded */
                strlcpy(s_reload_err, script_safe_mode_clear_error(cleared), sizeof(s_reload_err));
            } else {
                do_reload(!s_safe);
            }
        }
        /* the boot reload (generation 0) has no waiter: publishing it would overwrite a user reload's result */
        portENTER_CRITICAL(&s_rl_mux);
        bool published = script_rl_publish(&s_rl, (uint32_t)ev->b);
        if (published) {
            memcpy(s_rl_done_err, s_reload_err, sizeof(s_rl_done_err));
        }
        portEXIT_CRITICAL(&s_rl_mux);
        if (published) {
            xEventGroupSetBits(s_eg, BIT_RELOAD_DONE);
        }
        break;
    case EV_CALL: {
        const cJSON *fn = cJSON_GetObjectItem(ev->json, "fn");
        script_arg_t args[8];
        char *owned[8];
        int n, n_owned;
        bool ok = action_args(ev->json, args, &n, owned, &n_owned, 8);
        esp_err_t result = ESP_FAIL;
        s_call_err[0] = 0;
        if (!ok) {
            script_log("ERROR: out of memory preparing script action arguments");
            strlcpy(s_call_err, "out of memory preparing the arguments", sizeof(s_call_err));
        } else if (cJSON_IsString(fn)) {
            exec_begin(fn->valuestring);
            int r = call(fn->valuestring, args, n, true);
            exec_end();
            result = r == 0 ? ESP_OK : (r == 1 ? ESP_ERR_NOT_FOUND : ESP_FAIL);
            if (r == 0 && ev->wait) {
                /* only test actions have a waiter, and the test may have outlived its caller's wait (HTTP 202, "see
                 * the log"): record the success; ordinary key/knob actions stay quiet */
                script_log("action test: %s() finished ok", fn->valuestring);
            }
        }
        for (int i = 0; i < n_owned; i++) {
            free(owned[i]);
        }
        cJSON_Delete(ev->json);
        if (ev->wait) {
            ev->wait->result = result;
            strlcpy(ev->wait->err, s_call_err, sizeof(ev->wait->err));
            xSemaphoreGive(ev->wait->done);
            wait_release(ev->wait);
        }
        break;
    }
    case EV_BUTTON:
        exec_begin("on_button");
        call("on_button", (script_arg_t[]){ { SA_INT, { .i = ev->a } }, { SA_BOOL, { .b = (int)ev->b } } }, 2, false);
        exec_end();
        break;
    case EV_KNOB:
        exec_begin("on_knob");
        call("on_knob", (script_arg_t[]){ { SA_INT, { .i = ev->a } }, { SA_INT, { .i = ev->b } } }, 2, false);
        exec_end();
        break;
    case EV_KNOB_PRESS:
        exec_begin("on_knob_press");
        call("on_knob_press", (script_arg_t[]){ { SA_INT, { .i = ev->a } }, { SA_BOOL, { .b = (int)ev->b } } }, 2, false);
        exec_end();
        break;
    case EV_TOUCH: {
        static const char *const kinds[] = { "start", "move", "end" };
        exec_begin("on_touch");
        call("on_touch", (script_arg_t[]){ { SA_INT, { .i = ev->a } },
                                           { SA_STR, { .s = kinds[ev->b >= 0 && ev->b <= 2 ? ev->b : 0] } } }, 2, false);
        exec_end();
        break;
    }
    case EV_PAGE: {
        /* on_page(name, index): the page name (string, as in the config) and its index */
        exec_begin("on_page");
        call("on_page", (script_arg_t[]){ { SA_STR, { .s = ev->name } }, { SA_INT, { .i = ev->a } } }, 2, false);
        exec_end();
        break;
    }
    default:
        break;
    }
    if (s_vm_lost) {
        recover_vm();
    }
    flush_dirty();   /* overlays changed by label/bg/button_color/brightness: redraw once per handler */
}

static void script_task(void *arg)
{
    (void)arg;
    /* Berry recurses in C for some operations; the allocator refuses memory when this task's stack is nearly used up
     * (see script_alloc.h), so that becomes a Berry memory_error instead of a stack overflow. */
    script_alloc_set_stack_guard(xTaskGetStackStart(NULL), SCRIPT_STACK_RESERVE);
    uint32_t next_tick = now_ms() + (uint32_t)(s_tick_ms ? s_tick_ms : 1000);
    for (;;) {
        TickType_t wait = portMAX_DELAY;
        bool tick_on = s_tick_ms > 0 && (s_has & H_TICK);
        if (tick_on) {
            int32_t rem = (int32_t)(next_tick - now_ms());
            wait = rem <= 0 ? 0 : pdMS_TO_TICKS((uint32_t)rem) + 1;
        }
        if ((s_dirty || s_clear_pending) && wait > pdMS_TO_TICKS(200)) {
            wait = pdMS_TO_TICKS(200);   /* a redraw request that did not go out: try again soon */
        }
        ev_t ev;
        const bool got = xQueueReceive(s_q, &ev, wait) == pdTRUE;
        (void)stop_if_wanted();
        if (got) {
            handle(&ev);
        } else if (tick_on && (s_has & H_TICK) && (int32_t)(next_tick - now_ms()) <= 0) {
            exec_begin("on_tick");
            call("on_tick", NULL, 0, false);
            exec_end();
            if (s_vm_lost) {
                recover_vm();
            }
            flush_dirty();
            next_tick = now_ms() + (uint32_t)s_tick_ms;
        } else {
            flush_dirty();   /* (the wait may also have been cut short only to retry a redraw) */
            if (s_tick_ms > 0 && !tick_on) {
                next_tick = now_ms() + (uint32_t)s_tick_ms;
            }
        }
    }
}

static esp_err_t spawn_task(void)
{
    return xTaskCreate(script_task, "script", CONFIG_LDP_SCRIPT_TASK_STACK, NULL, 3, &s_task) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

/*
 * Supervisor (esp_timer task). It never touches the VM and never kills anything. Normal runaway scripts are stopped
 * cooperatively by the VM heartbeat (timeout_error, then a hard longjmp out of the VM; see script_vm.c). This timer
 * only covers what that cannot reach: a handler that is still running long after its deadline although the heartbeat
 * should have stopped it (stuck inside a native call, a Berry builtin that never returns, ...). The only remedy that
 * cannot orphan a lock or corrupt the heap is a clean restart; the next boot starts in safe mode so a script that
 * does this cannot boot-loop.
 */
#define SUP_GRACE_MS         3000       /* beyond the VM's own soft grace */
#define SUP_GRACE_NATIVE_MS  60000      /* blocking network calls are allowed to take longer */

static void supervisor_cb(void *arg)
{
    (void)arg;
    if (!s_run_start_ms) {
        return;
    }
    uint32_t limit = SCRIPT_VM_SOFT_GRACE_MS + (s_native_depth > 0 ? SUP_GRACE_NATIVE_MS : SUP_GRACE_MS);
    uint32_t over = script_vm_overrun_ms();
    if (over <= limit) {
        return;
    }
    script_log("ERROR: script handler is stuck %u ms past its budget; restarting the device (safe mode on next boot)",
               (unsigned)over);
    safe_enter_commit_reboot("script handler stuck beyond the hard deadline");
    esp_restart();
}

static esp_err_t request_reload(int32_t what, char *err, size_t err_len, uint32_t timeout_ms)
{
    if (!s_ready || !s_q || !s_rl_lock) {
        if (err && err_len) {
            strlcpy(err, "scripting unavailable", err_len);
        }
        return ESP_ERR_INVALID_STATE;
    }
    TickType_t start = xTaskGetTickCount();
    TickType_t total = pdMS_TO_TICKS(timeout_ms);
    /* one reload request at a time, so a result can only belong to the request that is waiting for it */
    if (xSemaphoreTake(s_rl_lock, total) != pdTRUE) {
        if (err && err_len) {
            strlcpy(err, "another reload is still in progress", err_len);
        }
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t ret = ESP_ERR_TIMEOUT;
    uint32_t gen = script_rl_request(&s_rl);
    xEventGroupClearBits(s_eg, BIT_RELOAD_DONE);
    ev_t e = { .type = EV_RELOAD, .a = what, .b = (int32_t)gen };
    if (xQueueSend(s_q, &e, pdMS_TO_TICKS(200)) != pdTRUE) {
        ret = ESP_ERR_NO_MEM;
        goto out;
    }
    for (;;) {
        TickType_t used = xTaskGetTickCount() - start;
        TickType_t left = used >= total ? 0 : total - used;
        if (!(xEventGroupWaitBits(s_eg, BIT_RELOAD_DONE, pdTRUE, pdFALSE, left) & BIT_RELOAD_DONE)) {
            /* it stays in the queue: cancel it, or it would run later (and could lift safe mode) after we said "failed" */
            portENTER_CRITICAL(&s_rl_mux);
            script_rl_cancel(&s_rl, gen);   /* only effective while it has not started running */
            portEXIT_CRITICAL(&s_rl_mux);
            if (err && err_len) {
                strlcpy(err, "reload timed out (script busy)", err_len);
            }
            goto out;
        }
        bool mine;
        portENTER_CRITICAL(&s_rl_mux);
        mine = script_rl_is_done(&s_rl, gen);
        if (mine && err && err_len) {
            strlcpy(err, s_rl_done_err, err_len);
        }
        bool failed = mine && s_rl_done_err[0];
        portEXIT_CRITICAL(&s_rl_mux);
        if (mine) {
            ret = failed ? ESP_FAIL : ESP_OK;
            goto out;
        }
        /* woken by an earlier (stale) request finishing: keep waiting for ours */
    }
out:
    xSemaphoreGive(s_rl_lock);
    return ret;
}

esp_err_t script_reload(char *err, size_t err_len, uint32_t timeout_ms) { return request_reload(RELOAD_USER, err, err_len, timeout_ms); }

esp_err_t script_stop(uint32_t timeout_ms)
{
    if (!s_ready) {
        return ESP_OK;      /* no script engine: nothing runs */
    }
    portENTER_CRITICAL(&s_rl_mux);
    script_rl_want_stop(&s_rl);     /* wanted even late, and also when the queue is full: then the task wakes up for what is in it */
    portEXIT_CRITICAL(&s_rl_mux);
    esp_err_t r = request_reload(RELOAD_STOP, NULL, 0, timeout_ms);
    return r == ESP_FAIL ? ESP_OK : r;      /* no memory for the empty VM, but the script is gone */
}

/* REQ-0014: run main.be on a dedicated task */
esp_err_t script_start(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    ev_t e = { .type = EV_RELOAD, .a = 0, .b = 0 };   /* autoload: skipped in safe mode; generation 0 = not a request */
    return xQueueSend(s_q, &e, 0) == pdTRUE ? ESP_OK : ESP_ERR_NO_MEM;
}

void script_skip_start(const char *why) { script_log("main.be not started: %s", why); }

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
    if (strlen(fn->valuestring) > SCRIPT_FN_NAME_MAX) {
        strlcpy(err, "script: \"fn\" is too long (max 63 characters)", n);
        return ESP_ERR_INVALID_ARG;
    }
    if (args && (!cJSON_IsArray(args) || cJSON_GetArraySize(args) > 8)) {
        strlcpy(err, "script: \"args\" must be an array (<= 8 items)", n);
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static esp_err_t act_enqueue(const cJSON *a, call_wait_t *w)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *copy = cJSON_Duplicate(a, true);
    if (!copy) {
        return ESP_ERR_NO_MEM;
    }
    ev_t e = { .type = EV_CALL, .json = copy, .wait = w };
    if (xQueueSend(s_q, &e, 0) != pdTRUE) {
        cJSON_Delete(copy);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* Normal triggers (keys, knobs): fire and forget -- an input event must not wait for the script. Errors show up in
 * /api/scripts/log. */
static esp_err_t act_execute(const cJSON *a)
{
    return act_enqueue(a, NULL);
}

esp_err_t script_action_test(const cJSON *a, uint32_t wait_ms, char *err, size_t err_len)
{
    if (err && err_len) {
        err[0] = 0;
    }
    if (!s_ready) {
        if (err && err_len) {
            strlcpy(err, "scripting unavailable", err_len);
        }
        return ESP_ERR_INVALID_STATE;
    }
    call_wait_t *w = calloc(1, sizeof(*w));
    if (!w) {
        return ESP_ERR_NO_MEM;
    }
    w->done = xSemaphoreCreateBinary();
    if (!w->done) {
        free(w);
        return ESP_ERR_NO_MEM;
    }
    w->refs = 2;   /* caller + script task */
    esp_err_t r = act_enqueue(a, w);
    if (r != ESP_OK) {
        w->refs = 1;
        wait_release(w);
        return r;
    }
    r = ESP_ERR_TIMEOUT;
    if (xSemaphoreTake(w->done, pdMS_TO_TICKS(wait_ms)) == pdTRUE) {
        r = w->result;
        if (err && err_len) {
            strlcpy(err, w->err, err_len);
        }
    }
    wait_release(w);
    return r;
}

static const action_type_t ACTION_TYPE_SCRIPT_BERRY = { .type = "script", .validate = act_validate, .execute = act_execute };

static void init_abort(void)
{
    if (s_sup) {
        esp_timer_stop(s_sup);   /* ESP_ERR_INVALID_STATE when it was never started: harmless */
        esp_timer_delete(s_sup);
        s_sup = NULL;
    }
    if (s_lb.e) {
        free(s_lb.e);   /* heap_caps_calloc() memory is released with free() as well */
        s_lb.e = NULL;
    }
    if (s_q) {
        vQueueDelete(s_q);
        s_q = NULL;
    }
    if (s_eg) {
        vEventGroupDelete(s_eg);
        s_eg = NULL;
    }
    if (s_rl_lock) {
        vSemaphoreDelete(s_rl_lock);
        s_rl_lock = NULL;
    }
    ESP_LOGE(TAG, "scripting is unavailable (initialisation failed); the rest of the firmware keeps running");
}

esp_err_t script_init(void)
{
    if (s_ready || s_q) {
        return ESP_ERR_INVALID_STATE;
    }
    s_safe_mtx = xSemaphoreCreateMutexStatic(&s_safe_mtx_buf);
    s_lb.e = heap_caps_calloc(SCRIPT_LOG_ENTRIES, sizeof(script_log_entry_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_lb.e) {
        s_lb.e = calloc(SCRIPT_LOG_ENTRIES, sizeof(script_log_entry_t));
    }
    script_alloc_set_limit((size_t)CONFIG_LDP_SCRIPT_HEAP_MAX_KB * 1024);
    /* Was the previous run killed (panic / watchdog) while script code was running? */
    script_boot_kind_t kind = boot_kind();
    bool crashed = script_safe_on_boot(&s_rtc, kind);
    s_safe = nvs_safe_get();
    if (crashed) {
        safe_enter("the previous run crashed while executing script code", "");
    }
    if (s_safe) {
        ESP_LOGW(TAG, "safe mode: main.be will not be loaded automatically");
    }
    /* Scripting is an optional feature: whatever fails below leaves it unavailable (s_ready stays false, everything
     * allocated here is released) and the caller carries on booting. */
    s_q = xQueueCreate(QUEUE_LEN, sizeof(ev_t));
    s_eg = xEventGroupCreate();
    s_rl_lock = xSemaphoreCreateMutex();
    if (!s_q || !s_eg || !s_rl_lock) {
        init_abort();
        return ESP_ERR_NO_MEM;
    }
    script_vm_set_host(&SCRIPT_ESP_HOST);
    script_vm_set_budget(CONFIG_LDP_SCRIPT_BUDGET_MS);
    esp_err_t err = actions_register(&ACTION_TYPE_SCRIPT_BERRY);   /* replaces the stub from act_script.c */
    if (err != ESP_OK) {
        init_abort();
        return err;
    }
    /* The supervisor is the only remedy for a handler stuck in native code: scripting is enabled only once it runs. */
    const esp_timer_create_args_t ta = { .callback = supervisor_cb, .name = "script_sup" };
    err = esp_timer_create(&ta, &s_sup);
    if (err == ESP_OK) {
        err = esp_timer_start_periodic(s_sup, 1000 * 1000);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "supervisor timer failed (%s)", esp_err_to_name(err));
        init_abort();
        return err;
    }
    err = spawn_task();
    if (err != ESP_OK) {
        init_abort();   /* the registered action type stays, but its execute() reports "unavailable" (s_ready is false) */
        return err;
    }
    s_ready = true;
    return ESP_OK;
}
