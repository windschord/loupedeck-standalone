/* The values of ld.save() in RAM and in script-data.json on the card, which is only written after a script changed one. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "script.h"
#include "script_priv.h"
#include "storage.h"

#define DATA_PATH     STORAGE_DATA_DIR "/script-data.json"
#define DATA_BAD_PATH DATA_PATH ".bad"
#define FILE_MAX      (2 * SCRIPT_DATA_MAX_BYTES)     /* room for the comma after each line */

static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_lock;        /* NULL: not loaded yet */
static script_data_t s_data;
static bool s_unreadable, s_no_writer;  /* saving is refused: see script_data_load() */
static bool s_deleted;                  /* saving is refused: see script_data_clear() */
static bool s_dirty;                    /* these and s_data are guarded by s_lock */

#define WRITE_MS 2000                   /* several ld.save() in a row make one write */
#define RETRY_MS 30000                  /* e.g. card full: do not hammer it */

/* REQ-0032: write the values if one was changed. False: failed, to be tried again. */
static bool write_pending(void)
{
    static bool reported;
    storage_lock();     /* until it is written: deleting all data must not run in between and then get the old values back */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool dirty = s_dirty;
    char *text = dirty ? script_data_text(&s_data) : NULL;
    s_dirty = false;
    xSemaphoreGive(s_lock);
    const bool ok = !dirty || (text && storage_write_file(DATA_PATH, text, strlen(text)) == ESP_OK);
    if (text && !ok) {
        storage_io_failed("saving script-data.json");
    }
    storage_unlock();
    free(text);
    if (!ok) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_dirty = true;
        xSemaphoreGive(s_lock);
        if (!reported) {
            script_log("ERROR: the values of ld.save() could not be saved (SD card full?, no memory?); trying again every %d s",
                       (WRITE_MS + RETRY_MS) / 1000);
        }
    }
    if (dirty) {
        reported = !ok;
    }
    return ok;
}

static void write_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(WRITE_MS));
        if (!write_pending()) {
            vTaskDelay(pdMS_TO_TICKS(RETRY_MS));
        }
    }
}

/* ESP_OK also if there is no file (*out is then NULL) */
static esp_err_t read_file(char **out)
{
    struct stat st;
    *out = NULL;
    if (stat(DATA_PATH, &st) != 0) {
        return errno == ENOENT && !storage_interrupted(DATA_PATH) ? ESP_OK : ESP_FAIL;
    }
    if (st.st_size <= 0 && storage_interrupted(DATA_PATH)) {
        return ESP_FAIL;
    }
    size_t want = st.st_size > FILE_MAX ? FILE_MAX : (size_t)st.st_size;   /* a cut file is not valid: goes to .bad */
    FILE *f = fopen(DATA_PATH, "rb");
    char *buf = f ? calloc(1, want + 1) : NULL;
    bool ok = buf && fread(buf, 1, want, f) == want;
    if (f) {
        fclose(f);
    }
    if (!ok) {
        free(buf);
        return ESP_FAIL;
    }
    *out = buf;
    return ESP_OK;
}

/* REQ-0032 */
void script_data_load(void)
{
    char *text;
    esp_err_t err = read_file(&text);
    script_data_result_t r = err == ESP_OK && text ? script_data_parse(&s_data, text) : SCRIPT_DATA_OK;
    if (r == SCRIPT_DATA_DAMAGED) {
        err = storage_copy_file(DATA_PATH, DATA_BAD_PATH);
        script_log("ERROR: script-data.json is damaged: starting without saved values (%s)",
                   err == ESP_OK ? "the file is kept as script-data.json.bad" : "it could not be copied to .bad");
    } else if (err != ESP_OK || r != SCRIPT_DATA_OK) {
        err = ESP_FAIL;         /* no memory: the file is fine */
        script_log("ERROR: script-data.json could not be read%s", r == SCRIPT_DATA_NO_MEM ? " (no memory)" : "");
    }
    free(text);
    if (err != ESP_OK) {
        storage_io_failed("reading script-data.json");
        s_unreadable = true;    /* ld.save() is refused until the next boot: it would replace what may still be fine */
    }
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);      /* from now on other tasks may use the data */
    if (xTaskCreate(write_task, "script_data", 6144, NULL, 1, NULL) != pdPASS) {
        s_no_writer = true;
        script_log("ERROR: no memory for the writer task: ld.save() is refused until the next start");
    }
}

script_data_result_t script_data_store(const char *name, const char *json)
{
    if (!s_lock) {
        return SCRIPT_DATA_UNREADABLE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    script_data_result_t r = s_deleted ? SCRIPT_DATA_DELETED : s_unreadable ? SCRIPT_DATA_UNREADABLE :
                             s_no_writer ? SCRIPT_DATA_NO_MEM : script_data_set(&s_data, name, json);
    s_dirty |= r == SCRIPT_DATA_OK;
    xSemaphoreGive(s_lock);
    return r;
}

script_data_result_t script_data_fetch(const char *name, char **json)
{
    *json = NULL;
    if (!s_lock) {
        return SCRIPT_DATA_OK;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    script_data_result_t r = script_data_get(&s_data, name, json);
    xSemaphoreGive(s_lock);
    return r;
}

/* The caller holds storage_lock(), so write_pending() is not in the middle of a write. */
void script_data_clear(void)
{
    struct stat st;
    if (!s_lock || stat(DATA_PATH, &st) == 0 || errno != ENOENT || storage_interrupted(DATA_PATH)) {
        return;     /* the deletion failed before it: go on with the values, and do not replace a file that could not be read */
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    script_data_free(&s_data);
    s_unreadable = false;
    s_dirty = false;
    s_deleted = true;       /* the running script still has the old values in its variables: it must not save them again */
    xSemaphoreGive(s_lock);
}

void script_data_new_vm(void)
{
    if (s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_deleted = false;
        xSemaphoreGive(s_lock);
    }
}
