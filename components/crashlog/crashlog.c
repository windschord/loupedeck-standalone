#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "crash_priv.h"
#include "storage.h"

static const char *TAG = "crashlog";

#define NVS_NS       "crash"
#define CRASH_DIR    STORAGE_DATA_DIR "/crash"
#define SCRIPTS_DIR  STORAGE_DATA_DIR "/scripts"
#define MAX_SCRIPTS  16
#define TIME_PLAUSIBLE 1577836800   /* 2020-01-01 */

RTC_NOINIT_ATTR crash_ctx_t crash_rtc;
RTC_NOINIT_ATTR crash_early_t crash_early;
static RTC_NOINIT_ATTR struct {
    uint32_t id, count, check;      /* the previous run ended with crash `id`, which came again `count` times; see sample_cb() */
} s_loop;
#define LOOP_CHECK (s_loop.id ^ s_loop.count ^ 0x10071007u)
volatile bool crash_collect;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

/* ------------------------------------------------------------------ NVS summaries */

static void slot_key(uint32_t id, char out[4])
{
    out[0] = 'r';
    out[1] = (char)('0' + id % CRASH_SLOTS);
    out[2] = 0;
}

int crashlog_list(crash_summary_t out[CRASH_SLOTS])
{
    int n = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return 0;
    }
    for (uint32_t i = 0; i < CRASH_SLOTS; i++) {
        char key[4];
        crash_summary_t s;
        size_t len = sizeof(s);
        slot_key(i, key);
        if (nvs_get_blob(h, key, &s, &len) != ESP_OK || len != sizeof(s) || s.version != CRASH_SUMMARY_VERSION) {
            continue;
        }
        int at = n++;
        for (; at > 0 && out[at - 1].id < s.id; at--) {
            out[at] = out[at - 1];
        }
        out[at] = s;
    }
    nvs_close(h);
    return n;
}

static esp_err_t write_slot(const crash_summary_t *s)
{
    char key[4];
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    slot_key(s->id, key);
    err = nvs_set_blob(h, key, s, sizeof(*s));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

/* REQ-0030: gives the crash its number. False: it is the latest one again (crash loop), nothing more to record. */
static bool save_summary(crash_summary_t *s)
{
    crash_summary_t have[CRASH_SLOTS];
    s->version = CRASH_SUMMARY_VERSION;
    const int n = crashlog_list(have);
    if (n > 0 && s_loop.check == LOOP_CHECK && s_loop.id == have[0].id && crash_is_loop(&have[0], s)) {
        s_loop.count++;
        s_loop.check = LOOP_CHECK;
        if (crash_store_count(s_loop.count) && s_loop.count > have[0].repeats) {
            have[0].repeats = s_loop.count;
            write_slot(&have[0]);
        }
        ESP_LOGE(TAG, "crash %u again (%u times): %s", (unsigned)have[0].id, (unsigned)s_loop.count, s->detail);
        return false;
    }
    s->id = n > 0 && have[0].id < CRASH_ID_MAX ? have[0].id + 1 : 1;
    s->repeats = s->folder = 0;
    s_loop.id = s->id;
    s_loop.count = 0;
    s_loop.check = LOOP_CHECK;
    esp_err_t err = write_slot(s);
    ESP_LOGE(TAG, "crash %u: %s, %s, script handler '%s' (NVS: %s)", (unsigned)s->id, crash_kind_name(s->kind), s->detail,
             s->handler, esp_err_to_name(err));
    return true;
}

/* ------------------------------------------------------------------ card */

static void report_path(uint32_t folder, char *out, size_t len)
{
    snprintf(out, len, CRASH_DIR "/%06u/report.txt", (unsigned)folder);
}

static size_t read_report(uint32_t folder, char *out, size_t len)
{
    char path[STORAGE_PATH_MAX];
    report_path(folder, path, sizeof(path));
    storage_lock();
    FILE *f = fopen(path, "rb");
    size_t n = f ? fread(out, 1, len, f) : 0;
    if (f) {
        fclose(f);
    }
    storage_unlock();
    return n;
}

size_t crashlog_report(uint32_t id, char *out, size_t len)
{
    crash_summary_t s[CRASH_SLOTS];
    int i = crashlog_list(s) - 1;
    while (i >= 0 && s[i].id != id) {
        i--;
    }
    if (i < 0) {
        return read_report(id, out, len);       /* older than what NVS holds */
    }
    crash_ctx_t *c = calloc(1, sizeof(*c));
    if (!c) {
        return 0;
    }
    c->s = s[i];
    size_t n = s[i].folder ? read_report(s[i].folder, out, len) : 0;
    if (n > 0) {
        /* The card may have been used in another device: the part that comes from the summary must be the same. */
        char head[400];
        crash_format(c, head, sizeof(head));
        const char *end = strstr(head, "\npage:");
        const size_t same = end ? (size_t)(end - head) : 0;
        if (n < same || memcmp(out, head, same) != 0) {
            n = 0;
        }
    }
    if (n == 0) {
        n = crash_format(c, out, len);
    }
    free(c);
    return n;
}

/* Folders NNNNNN: how many, the lowest and the highest number (0: none). */
static int scan_dirs(uint32_t *lowest, uint32_t *highest)
{
    int n = 0;
    *lowest = *highest = 0;
    DIR *d = opendir(CRASH_DIR);
    if (!d) {
        return 0;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        uint32_t id = strspn(e->d_name, "0123456789") == 6 && e->d_name[6] == 0 ? (uint32_t)strtoul(e->d_name, NULL, 10) : 0;
        if (id) {
            n++;
            *lowest = *lowest == 0 || id < *lowest ? id : *lowest;
            *highest = id > *highest ? id : *highest;
        }
    }
    closedir(d);
    return n;
}

static void prune_dirs(void)
{
    uint32_t lowest, highest;
    for (int n = scan_dirs(&lowest, &highest); n > CRASH_KEEP_DIRS; n--) {
        char path[STORAGE_PATH_MAX];
        snprintf(path, sizeof(path), CRASH_DIR "/%06u", (unsigned)lowest);
        if (storage_remove_tree(path) != ESP_OK) {
            return;
        }
        scan_dirs(&lowest, &highest);
    }
}

/* The ids come from NVS, which may be newer than the card (erased, another device): never reuse a folder, and stay above
 * the others because the lowest are deleted first. 0: no number left. */
static uint32_t new_folder(uint32_t id)
{
    uint32_t lowest, highest;
    scan_dirs(&lowest, &highest);
    return highest < id ? id : highest < CRASH_ID_MAX ? highest + 1 : 0;
}

static void copy_scripts(const char *dir)
{
    DIR *d = opendir(SCRIPTS_DIR);
    if (!d) {
        return;
    }
    struct dirent *e;
    for (int n = 0; n < MAX_SCRIPTS && (e = readdir(d)) != NULL;) {
        size_t l = strlen(e->d_name);
        char from[STORAGE_PATH_MAX], to[STORAGE_PATH_MAX];
        if (l > 3 && strcmp(e->d_name + l - 3, ".be") == 0 &&
            snprintf(from, sizeof(from), SCRIPTS_DIR "/%s", e->d_name) < (int)sizeof(from) &&
            snprintf(to, sizeof(to), "%s/%s", dir, e->d_name) < (int)sizeof(to)) {
            storage_copy_file(from, to);
            n++;
        }
    }
    closedir(d);
}

/* The slot may have changed since c->s was copied: repeated, or taken by newer crashes. */
static void set_folder(uint32_t id, uint32_t folder)
{
    crash_summary_t have[CRASH_SLOTS];
    for (int i = crashlog_list(have) - 1; i >= 0; i--) {
        if (have[i].id == id) {
            have[i].folder = folder;
            write_slot(&have[i]);
        }
    }
}

/* REQ-0030: the full record */
static void save_details(crash_ctx_t *c)
{
    char *buf = malloc(CRASH_REPORT_BYTES);
    if (!buf) {
        return;
    }
    size_t n = crash_format(c, buf, CRASH_REPORT_BYTES);
    storage_lock();
    const uint32_t folder = new_folder(c->s.id);
    if (folder) {
        char dir[STORAGE_PATH_MAX], path[STORAGE_PATH_MAX];
        snprintf(dir, sizeof(dir), CRASH_DIR "/%06u", (unsigned)folder);
        report_path(folder, path, sizeof(path));
        mkdir(CRASH_DIR, 0755);
        mkdir(dir, 0755);
        if (storage_write_file(path, buf, n) == ESP_OK) {
            set_folder(c->s.id, folder);
            copy_scripts(dir);
            prune_dirs();
        } else {
            storage_io_failed("saving a crash report");
        }
    }
    storage_unlock();
    free(buf);
}

/* ------------------------------------------------------------------ boot */

static void begin_run(void)
{
    crash_ctx_t *c = &crash_rtc;
    crash_collect = false;
    memset(c, 0, sizeof(*c));
    const esp_app_desc_t *app = esp_app_get_description();
    crash_str(c->s.fw, app->version, sizeof(c->s.fw));
    memcpy(c->s.elf_sha, app->app_elf_sha256, sizeof(c->s.elf_sha));
    c->s.page = -1;
    c->magic = CRASH_MAGIC;
    crash_collect = true;
}

/* The boot itself crashed, before this run was being collected: only the summary. */
static void record_boot_crash(esp_reset_reason_t r, crash_kind_t kind, const crash_early_t *e)
{
    crash_summary_t s = { .kind = (uint8_t)kind, .reset_reason = (uint8_t)r, .page = -1 };
    const esp_app_desc_t *app = esp_app_get_description();
    crash_str(s.fw, app->version, sizeof(s.fw));
    memcpy(s.elf_sha, app->app_elf_sha256, sizeof(s.elf_sha));
    char why[sizeof(s.detail)] = "no details";
    if (e) {
        s.core = (uint8_t)e->core;
        s.pc = e->regs[0];
        s.ra = e->regs[1];
        s.cause = e->regs[34];
        s.addr = e->regs[35];
        memcpy(why, e->detail, sizeof(why));
        why[sizeof(why) - 1] = 0;
        char task[sizeof(s.task)];
        memcpy(task, e->task, sizeof(task));
        task[sizeof(task) - 1] = 0;
        crash_str(s.task, task, sizeof(s.task));
    }
    char detail[sizeof(why) + 16];
    snprintf(detail, sizeof(detail), "during boot: %s", why);
    crash_str(s.detail, detail, sizeof(s.detail));
    save_summary(&s);
}

void crashlog_boot(void)
{
    const esp_reset_reason_t r = esp_reset_reason();
    crash_ctx_t *c = &crash_rtc;
    if (r == ESP_RST_POWERON) {
        crash_early.magic = 0;
        begin_run();
        return;
    }
    const bool panic = r == ESP_RST_PANIC || r == ESP_RST_CPU_LOCKUP;
    const bool wdt = r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT;
    const bool brownout = r == ESP_RST_BROWNOUT;
    const bool early = crash_early.magic == CRASH_EARLY_MAGIC;
    const bool known = c->magic == CRASH_MAGIC;
    bool explained = !known;            /* the reset reason belongs to the run in crash_rtc (or nothing is known about it) */
    if (known && !c->done) {
        /* If the boot after that run failed as well, the reset reason is about that boot. */
        const bool captured = c->s.kind == CRASH_PANIC;     /* the panic handler ran at the end of that run */
        const bool later = early || (captured && brownout);
        crash_kind_t kind = later ? crash_evaluate(c, captured, false, false) : crash_evaluate(c, panic, wdt, brownout);
        c->s.reset_reason = later ? 0 : (uint8_t)r;
        c->pending_id = kind != CRASH_NONE && save_summary(&c->s) ? c->s.id : 0;    /* details: crashlog_start() */
        c->done = 1;
        explained = !later;
    }
    if (early || (!explained && (panic || wdt || brownout))) {
        record_boot_crash(r, wdt ? CRASH_WATCHDOG : brownout ? CRASH_BROWNOUT : CRASH_PANIC, early ? &crash_early : NULL);
    }
    crash_early.magic = 0;
    if (!known || !c->pending_id) {
        begin_run();
    }
}

static void sample_cb(void *arg)
{
    (void)arg;
    crash_summary_t *s = &crash_rtc.s;
    s->uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    if (s->uptime_s >= CRASH_LOOP_S) {
        s_loop.check = ~LOOP_CHECK;     /* this run is a normal one: the same crash later is a new incident */
    }
    time_t now = time(NULL);
    s->time = now > TIME_PLAUSIBLE ? now : 0;
    s->heap_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    s->heap_int_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    s->heap_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
}

void crashlog_start(void)
{
    crash_ctx_t *c = &crash_rtc;
    if (!crash_collect) {
        if (c->pending_id) {
            c->pending_id = 0;      /* one try: if saving it crashes, do not do that again at every boot */
            save_details(c);
        }
        begin_run();
    }
    static esp_timer_handle_t s_timer;
    const esp_timer_create_args_t ta = { .callback = sample_cb, .name = "crashlog" };
    if (esp_timer_create(&ta, &s_timer) != ESP_OK || esp_timer_start_periodic(s_timer, 1000 * 1000) != ESP_OK) {
        ESP_LOGW(TAG, "no periodic sampling (uptime and heap will be missing in crash reports)");
    }
}

/* ------------------------------------------------------------------ clues */

void crashlog_handler(const char *name)
{
    if (crash_collect) {
        crash_str(crash_rtc.s.handler, name, sizeof(crash_rtc.s.handler));
        crashlog_native(NULL, "", 0);
    }
}

void crashlog_native(const char *name, const char *src, int line)
{
    if (crash_collect) {
        crash_summary_t *s = &crash_rtc.s;
        if (src) {      /* else keep it: the last known place in this handler */
            s->line = line > 0 && line <= UINT16_MAX ? (uint16_t)line : 0;
            crash_str(s->source, src, sizeof(s->source));
        }
        crash_str(s->native, name, sizeof(s->native));
    }
}

void crashlog_script(uint32_t hash, uint32_t vm_heap)
{
    if (crash_collect) {
        crash_rtc.s.script_hash = hash;
        crash_rtc.s.heap_vm = vm_heap;
    }
}

void crashlog_page(int page)
{
    if (crash_collect) {
        crash_rtc.s.page = (int16_t)page;
    }
}

void crashlog_input(const char *what, int id, int value)
{
    if (!crash_collect) {
        return;
    }
    crash_input_t e = { .t_ms = (uint32_t)(esp_timer_get_time() / 1000), .id = (int16_t)id, .value = (int16_t)value };
    crash_str(e.what, what, sizeof(e.what));
    portENTER_CRITICAL(&s_mux);
    crash_rtc.input[crash_rtc.input_n % CRASH_INPUTS] = e;
    crash_rtc.input_n++;
    portEXIT_CRITICAL(&s_mux);
}

void crashlog_log(uint32_t t_ms, const char *line)
{
    if (!crash_collect) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    uint32_t i = crash_rtc.log_n % CRASH_LOG_LINES;
    crash_rtc.log_ms[i] = t_ms;
    crash_str(crash_rtc.log[i], line, CRASH_LOG_LEN);
    crash_rtc.log_n++;
    portEXIT_CRITICAL(&s_mux);
}

void crashlog_stuck(const char *why, struct tskTaskControlBlock *task)
{
    if (crash_collect) {
        crash_snapshot(&crash_rtc, task);
        crash_str(crash_rtc.s.detail, why, sizeof(crash_rtc.s.detail));
        crash_rtc.s.kind = CRASH_STUCK;
    }
}

void crashlog_hang(const char *why, const char *handler, const char *src, int line)
{
    if (!crash_collect) {
        return;
    }
    crash_ctx_t *c = malloc(sizeof(*c));
    if (!c) {
        return;
    }
    *c = crash_rtc;
    c->panic_valid = 0;
    c->s.kind = CRASH_HANG;
    crash_str(c->s.detail, why, sizeof(c->s.detail));
    crash_str(c->s.handler, handler, sizeof(c->s.handler));
    crash_str(c->s.source, src, sizeof(c->s.source));
    c->s.line = line > 0 && line <= UINT16_MAX ? (uint16_t)line : 0;
    if (save_summary(&c->s)) {
        save_details(c);
    }
    free(c);
}
