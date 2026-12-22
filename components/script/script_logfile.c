/*
 * Copies the script log (prints and errors with their traceback) from the RAM ring to the card: every 2 s, only when there
 * are new lines. Two files of at most LOGFILE_MAX_BYTES: script.log and the one before it, script.1.log.
 */
#include <inttypes.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "script_logbuf.h"
#include "script.h"
#include "script_priv.h"
#include "storage.h"

static const char *TAG = "script_log";

#define LOG_DIR           STORAGE_DATA_DIR "/log"
#define LOG_PATH          LOG_DIR "/script.log"
#define LOG_OLD_PATH      LOG_DIR "/script.1.log"
#define LOGFILE_MAX_BYTES (256 * 1024)
#define FLUSH_MS          2000
#define TIME_PLAUSIBLE    1577836800   /* 2020-01-01 */

static void stamp(FILE *f)
{
    time_t now = time(NULL);
    if (now > TIME_PLAUSIBLE) {
        struct tm tm;
        char b[32];
        gmtime_r(&now, &tm);
        strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%SZ", &tm);
        fprintf(f, "%s ", b);
    }
}

/* Append everything newer than *seen. */
static bool flush(uint32_t *seen, bool *first)
{
    struct stat st;
    mkdir(LOG_DIR, 0755);       /* also gone after /api/storage/format */
    if (stat(LOG_PATH, &st) == 0 && st.st_size >= LOGFILE_MAX_BYTES) {
        /* copied, not renamed: see apply_tmp() in storage_fs.c */
        if (storage_copy_file(LOG_PATH, LOG_OLD_PATH) != ESP_OK || unlink(LOG_PATH) != 0) {
            return false;
        }
    }
    FILE *f = fopen(LOG_PATH, "a");
    if (!f) {
        return false;
    }
    if (*first) {
        stamp(f);
        fprintf(f, "--- start, firmware %s ---\n", esp_app_get_description()->version);
    }
    script_log_entry_t e;
    uint32_t next = *seen + 1;
    for (uint32_t head = script_log_head(); next <= head; next++) {
        if (!script_log_entry(next, &e)) {
            uint32_t from = script_log_oldest();
            fprintf(f, "(%" PRIu32 " lines lost)\n", from - next);
            next = from - 1;
            continue;
        }
        stamp(f);
        fprintf(f, "[%" PRIu32 ".%03" PRIu32 "] %s\n", e.t_ms / 1000, e.t_ms % 1000, e.msg);
    }
    bool ok = !ferror(f) && fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = fclose(f) == 0 && ok;
    if (ok) {
        *seen = next - 1;
        *first = false;
    }
    return ok;
}

static void log_task(void *arg)
{
    (void)arg;
    uint32_t seen = 0;
    bool first = true;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(FLUSH_MS));
        if (script_log_head() == seen) {
            continue;
        }
        storage_lock();
        bool ok = flush(&seen, &first);
        storage_unlock();
        if (!ok) {
            storage_io_failed("writing the script log");
            vTaskDelay(pdMS_TO_TICKS(30000));    /* e.g. card full: do not hammer it */
        }
    }
}

/* REQ-0031 */
void script_logfile_start(void)
{
    if (xTaskCreate(log_task, "script_log", 4096, NULL, 1, NULL) != pdPASS) {
        ESP_LOGW(TAG, "no memory for the log writer: the script log is only kept in RAM");
    }
}
