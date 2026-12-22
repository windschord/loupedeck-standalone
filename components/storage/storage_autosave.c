/* Files that hold a value which changes often (see storage.h). No hardware access: tested on the host. */
#include <stdlib.h>
#include <string.h>
#include "storage.h"

static storage_autosave_t *s_files;     /* only changed at boot, before the saver task runs */

void storage_autosave_add(storage_autosave_t *a)
{
    a->next = s_files;
    s_files = a;
}

void storage_autosave_mark(storage_autosave_t *a)
{
    __atomic_store_n(&a->dirty, true, __ATOMIC_RELEASE);
}

/* REQ-0032, REQ-0033 */
bool storage_autosave_run(void)
{
    bool ok = true;
    storage_lock();
    for (storage_autosave_t *a = s_files; a; a = a->next) {
        if (a->wait > 0) {
            a->wait--;
            continue;
        }
        if (!__atomic_exchange_n(&a->dirty, false, __ATOMIC_ACQ_REL)) {     /* before text(): a later change marks it again */
            continue;
        }
        char *text = a->text();
        if (text && a->last && strcmp(text, a->last) == 0) {
            free(text);     /* changed back: spare the card */
            continue;
        }
        free(a->last);
        a->last = text;
        if (!text || storage_write_file(a->path, text, strlen(text)) != ESP_OK) {
            if (text) {
                storage_io_failed(a->path);
            }
            free(a->last);
            a->last = NULL;     /* it is not known what the file holds now */
            storage_autosave_mark(a);
            a->wait = STORAGE_AUTOSAVE_RETRY;
            ok = false;
        }
    }
    storage_unlock();
    return ok;
}

void storage_autosave_forget(void)
{
    storage_lock();
    for (storage_autosave_t *a = s_files; a; a = a->next) {
        free(a->last);
        a->last = NULL;
        a->wait = 0;
        __atomic_store_n(&a->dirty, false, __ATOMIC_RELEASE);
    }
    storage_unlock();
}
