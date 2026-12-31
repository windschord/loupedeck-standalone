#include "svc_img_card.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "storage.h"

#define MAGIC      0x3143504cu     /* "LPC1" */
#define TAG_BYTES  16
#define FREE_AFTER (64ull << 20)   /* the settings, icons and scripts always come first */

typedef struct {
    uint32_t magic, at;
    uint64_t key;
    uint8_t id[8];
    uint8_t iv[12];
    uint32_t zero;
} head_t;
_Static_assert(sizeof(head_t) == 40, "the format of the file");
_Static_assert(sizeof(head_t) + SVC_CARD_PIX_BYTES + TAG_BYTES <= SVC_CARD_SLOT_BYTES, "a picture fits into its place");

bool svc_card_expired(const svc_card_slot_t *s, uint32_t now)
{
    return now >= SVC_CARD_CLOCK_SET && (now - s->at >= SVC_CARD_KEEP_S);   /* also one from the future: the difference wraps */
}

int svc_card_find(const svc_card_slot_t *s, int n, uint64_t key, uint32_t now)
{
    for (int i = 0; key && i < n; i++) {
        if (s[i].key == key) {
            return svc_card_expired(&s[i], now) ? -1 : i;
        }
    }
    return -1;
}

int svc_card_victim(const svc_card_slot_t *s, int n)
{
    int best = 0;
    for (int i = 0; i < n; i++) {
        if (s[i].key == 0) {
            return i;
        }
        if (s[i].at < s[best].at) {
            best = i;
        }
    }
    return best;
}

static svc_card_result_t open_file(const char *path, int flags, int *fd)
{
    *fd = open(path, flags);
    return *fd >= 0 ? SVC_CARD_OK : errno == ENOENT ? SVC_CARD_NONE : SVC_CARD_FAILED;
}

static bool seek_to(int fd, int slot)
{
    const off_t at = (off_t)slot * SVC_CARD_SLOT_BYTES;
    return lseek(fd, at, SEEK_SET) == at;
}

static bool ours(const head_t *h, const svc_card_secret_t *k)
{
    return h->magic == MAGIC && h->key && !memcmp(h->id, k->id, sizeof(h->id));
}

svc_card_result_t svc_card_scan(const char *path, const svc_card_secret_t *k, svc_card_slot_t *s)
{
    memset(s, 0, sizeof(*s) * SVC_CARD_SLOTS);
    int fd = -1;
    svc_card_result_t r = SVC_CARD_OK;
    for (int i = 0; i < SVC_CARD_SLOTS && r == SVC_CARD_OK; i++) {
        if (i % 32 == 0) {   /* let others use the card in between */
            storage_lock();
            r = open_file(path, O_RDONLY, &fd);
            if (r != SVC_CARD_OK) {
                storage_unlock();
                break;
            }
        }
        head_t h;
        const ssize_t n = seek_to(fd, i) ? read(fd, &h, sizeof(h)) : -1;
        if (n != (ssize_t)sizeof(h)) {
            r = n < 0 ? SVC_CARD_FAILED : SVC_CARD_NONE;   /* short: the power failed while it was made */
        } else if (ours(&h, k)) {
            s[i] = (svc_card_slot_t){ h.key, h.at };
        }
        if (i % 32 == 31 || r != SVC_CARD_OK) {
            close(fd);
            storage_unlock();
        }
    }
    if (r != SVC_CARD_OK) {
        memset(s, 0, sizeof(*s) * SVC_CARD_SLOTS);
    }
    return r;
}

svc_card_result_t svc_card_create(const char *path)
{
    const off_t size = (off_t)SVC_CARD_SLOTS * SVC_CARD_SLOT_BYTES;
    svc_card_result_t r = SVC_CARD_FAILED;
    storage_lock();
    if (storage_free_bytes() >= (uint64_t)size + FREE_AFTER) {
        const int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            const char last = 0;
            bool ok = lseek(fd, size - 1, SEEK_SET) == size - 1 && write(fd, &last, 1) == 1 && fsync(fd) == 0;
            ok = close(fd) == 0 && ok;
            r = ok ? SVC_CARD_OK : SVC_CARD_FAILED;
        }
        if (r != SVC_CARD_OK) {
            unlink(path);
        }
    }
    storage_unlock();
    return r;
}

svc_card_result_t svc_card_read(const char *path, const svc_card_secret_t *k, int slot, uint64_t key, void *pix)
{
    const size_t len = SVC_CARD_SLOT_BYTES;
    uint8_t *b = malloc(len);
    if (!b) {
        return SVC_CARD_NONE;
    }
    int fd;
    storage_lock();
    svc_card_result_t r = open_file(path, O_RDONLY, &fd);
    if (r == SVC_CARD_OK) {
        if (!seek_to(fd, slot) || read(fd, b, len) != (ssize_t)len) {
            r = SVC_CARD_FAILED;
        }
        close(fd);
    }
    storage_unlock();
    if (r == SVC_CARD_OK) {
        head_t h;
        memcpy(&h, b, sizeof(h));
        if (!ours(&h, k) || h.key != key || !svc_card_unseal(k->key, h.iv, b, sizeof(h), b + sizeof(h), SVC_CARD_PIX_BYTES, pix)) {
            r = SVC_CARD_NONE;   /* replaced meanwhile, or not written to its end */
        }
    }
    free(b);
    return r;
}

static svc_card_result_t put(const char *path, int slot, const void *data, size_t len)
{
    int fd;
    storage_lock();
    svc_card_result_t r = open_file(path, O_RDWR, &fd);
    if (r == SVC_CARD_OK) {
        bool ok = seek_to(fd, slot) && write(fd, data, len) == (ssize_t)len && fsync(fd) == 0;
        ok = close(fd) == 0 && ok;
        r = ok ? SVC_CARD_OK : SVC_CARD_FAILED;
    }
    storage_unlock();
    return r;
}

svc_card_result_t svc_card_write(const char *path, const svc_card_secret_t *k, int slot, uint64_t key, uint32_t at, const void *pix)
{
    const size_t len = SVC_CARD_SLOT_BYTES;
    uint8_t *b = calloc(1, len);
    if (!b) {
        return SVC_CARD_FAILED;
    }
    head_t h = { .magic = MAGIC, .at = at, .key = key };
    memcpy(h.id, k->id, sizeof(h.id));
    svc_card_result_t r = SVC_CARD_FAILED;
    if (svc_card_random(h.iv, sizeof(h.iv))) {
        memcpy(b, &h, sizeof(h));
        if (svc_card_seal(k->key, h.iv, b, sizeof(h), pix, SVC_CARD_PIX_BYTES, b + sizeof(h))) {
            r = put(path, slot, b, len);
        }
    }
    free(b);
    return r;
}

svc_card_result_t svc_card_wipe(const char *path, int slot)
{
    const head_t none = { 0 };
    return put(path, slot, &none, sizeof(none));   /* without its iv nobody can open the rest */
}

void svc_card_delete(const char *path)
{
    storage_lock();
    unlink(path);
    storage_unlock();
}
