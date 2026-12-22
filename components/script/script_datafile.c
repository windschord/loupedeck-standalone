/* The values of ld.save() in RAM and in script-data.json on the card. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "script.h"
#include "script_priv.h"
#include "storage.h"

#define DATA_PATH     STORAGE_DATA_DIR "/script-data.json"
#define DATA_BAD_PATH DATA_PATH ".bad"
#define FILE_MAX      (2 * SCRIPT_DATA_MAX_BYTES)     /* room for the comma after each line */

static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_lock;        /* NULL: not loaded yet */
static script_data_t s_data;
static bool s_unreadable;

static char *data_text(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    char *t = script_data_text(&s_data);
    xSemaphoreGive(s_lock);
    return t;
}

static storage_autosave_t s_file = { .path = DATA_PATH, .text = data_text };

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

/* REQ-0033 */
void script_data_load(void)
{
    char *text;
    esp_err_t err = read_file(&text);
    if (err == ESP_OK && text && !script_data_parse(&s_data, text)) {
        err = storage_copy_file(DATA_PATH, DATA_BAD_PATH);
        script_log("ERROR: script-data.json is damaged: starting without saved values (%s)",
                   err == ESP_OK ? "the file is kept as script-data.json.bad" : "it could not be copied to .bad");
    } else if (err != ESP_OK) {
        script_log("ERROR: script-data.json could not be read");
    }
    free(text);
    if (err != ESP_OK) {
        storage_io_failed("reading script-data.json");
        s_unreadable = true;    /* ld.save() is refused until the next boot: it would replace what may still be fine */
    }
    storage_autosave_add(&s_file);
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);      /* last: from now on other tasks may use the data */
}

script_data_result_t script_data_store(const char *name, const char *json)
{
    if (!s_lock || s_unreadable) {
        return SCRIPT_DATA_UNREADABLE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    script_data_result_t r = script_data_set(&s_data, name, json);
    xSemaphoreGive(s_lock);
    if (r == SCRIPT_DATA_OK) {
        storage_autosave_mark(&s_file);
    }
    return r;
}

char *script_data_fetch(const char *name)
{
    if (!s_lock) {
        return NULL;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    char *json = script_data_get(&s_data, name);
    xSemaphoreGive(s_lock);
    return json;
}

void script_data_clear(void)
{
    if (s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        script_data_free(&s_data);
        s_unreadable = false;
        xSemaphoreGive(s_lock);
        storage_autosave_mark(&s_file);
    }
}
