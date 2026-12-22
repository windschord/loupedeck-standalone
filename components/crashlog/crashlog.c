#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
static volatile bool s_collect;     /* false: crash_rtc still holds the previous run */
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

/* REQ-0030: gives the crash its number */
static void save_summary(crash_summary_t *s)
{
    crash_summary_t have[CRASH_SLOTS];
    s->version = CRASH_SUMMARY_VERSION;
    s->id = crashlog_list(have) > 0 ? have[0].id + 1 : 1;
    char key[4];
    slot_key(s->id, key);
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, key, s, sizeof(*s));
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    ESP_LOGE(TAG, "crash %u: %s, %s, script handler '%s' (NVS: %s)", (unsigned)s->id, crash_kind_name(s->kind), s->detail,
             s->handler, esp_err_to_name(err));
}

/* ------------------------------------------------------------------ card */

void crashlog_report_path(uint32_t id, char *out, size_t len)
{
    snprintf(out, len, CRASH_DIR "/%06u/report.txt", (unsigned)id);
}

static void prune_dirs(void)
{
    for (;;) {
        unsigned oldest = 0;
        int n = 0;
        DIR *d = opendir(CRASH_DIR);
        if (!d) {
            return;
        }
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            char *end;
            unsigned long id = strtoul(e->d_name, &end, 10);
            if (id > 0 && *end == 0) {
                n++;
                oldest = oldest == 0 || id < oldest ? (unsigned)id : oldest;
            }
        }
        closedir(d);
        char path[STORAGE_PATH_MAX];
        snprintf(path, sizeof(path), CRASH_DIR "/%06u", oldest);
        if (n <= CRASH_KEEP_DIRS || storage_remove_tree(path) != ESP_OK) {
            return;
        }
    }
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

/* REQ-0030: the full record */
static void save_details(const crash_ctx_t *c)
{
    char dir[STORAGE_PATH_MAX], path[STORAGE_PATH_MAX];
    snprintf(dir, sizeof(dir), CRASH_DIR "/%06u", (unsigned)c->s.id);
    crashlog_report_path(c->s.id, path, sizeof(path));
    char *buf = malloc(CRASH_REPORT_BYTES);
    if (!buf) {
        return;
    }
    size_t n = crash_format(c, buf, CRASH_REPORT_BYTES);
    storage_lock();
    mkdir(CRASH_DIR, 0755);
    mkdir(dir, 0755);
    esp_err_t err = storage_write_file(path, buf, n);
    if (err == ESP_OK) {
        copy_scripts(dir);
        prune_dirs();
    } else {
        storage_io_failed("saving a crash report");
    }
    storage_unlock();
    free(buf);
}

/* ------------------------------------------------------------------ boot */

static void begin_run(void)
{
    crash_ctx_t *c = &crash_rtc;
    s_collect = false;
    memset(c, 0, sizeof(*c));
    const esp_app_desc_t *app = esp_app_get_description();
    crash_str(c->s.fw, app->version, sizeof(c->s.fw));
    memcpy(c->s.elf_sha, app->app_elf_sha256, sizeof(c->s.elf_sha));
    c->s.page = -1;
    c->magic = CRASH_MAGIC;
    s_collect = true;
}

void crashlog_boot(void)
{
    esp_reset_reason_t r = esp_reset_reason();
    crash_ctx_t *c = &crash_rtc;
    if (r == ESP_RST_POWERON || c->magic != CRASH_MAGIC) {
        begin_run();
        return;
    }
    if (c->pending_id) {
        return;     /* already in NVS; this boot is the restart after a card was inserted */
    }
    crash_kind_t kind = crash_evaluate(c, r == ESP_RST_PANIC || r == ESP_RST_CPU_LOCKUP,
                                       r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT, r == ESP_RST_BROWNOUT);
    if (kind != CRASH_NONE) {
        c->s.reset_reason = (uint8_t)r;
        save_summary(&c->s);
        c->pending_id = c->s.id;
        return;     /* the details stay in RTC memory until crashlog_start() */
    }
    begin_run();
}

static void sample_cb(void *arg)
{
    (void)arg;
    crash_summary_t *s = &crash_rtc.s;
    s->uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    time_t now = time(NULL);
    s->time = now > TIME_PLAUSIBLE ? now : 0;
    s->heap_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    s->heap_int_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    s->heap_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
}

void crashlog_start(void)
{
    crash_ctx_t *c = &crash_rtc;
    if (c->pending_id) {
        save_details(c);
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
    if (s_collect) {
        crash_str(crash_rtc.s.handler, name, sizeof(crash_rtc.s.handler));
        crashlog_native(NULL, NULL, 0);
    }
}

void crashlog_native(const char *name, const char *src, int line)
{
    if (s_collect) {
        crash_summary_t *s = &crash_rtc.s;
        s->line = line > 0 && line <= UINT16_MAX ? (uint16_t)line : 0;
        crash_str(s->source, src, sizeof(s->source));
        crash_str(s->native, name, sizeof(s->native));
    }
}

void crashlog_script(uint32_t hash, uint32_t vm_heap)
{
    if (s_collect) {
        crash_rtc.s.script_hash = hash;
        crash_rtc.s.heap_vm = vm_heap;
    }
}

void crashlog_page(int page)
{
    if (s_collect) {
        crash_rtc.s.page = (int16_t)page;
    }
}

void crashlog_input(const char *what, int id, int value)
{
    if (!s_collect) {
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
    if (!s_collect) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    uint32_t i = crash_rtc.log_n % CRASH_LOG_LINES;
    crash_rtc.log_ms[i] = t_ms;
    crash_str(crash_rtc.log[i], line, CRASH_LOG_LEN);
    crash_rtc.log_n++;
    portEXIT_CRITICAL(&s_mux);
}

void crashlog_stuck(const char *why)
{
    if (s_collect) {
        crash_str(crash_rtc.s.detail, why, sizeof(crash_rtc.s.detail));
        crash_rtc.s.kind = CRASH_STUCK;
    }
}

void crashlog_hang(const char *why, const char *handler)
{
    if (!s_collect) {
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
    save_summary(&c->s);
    save_details(c);
    free(c);
}
