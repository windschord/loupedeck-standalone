#include <stdint.h>
#include <stdlib.h>
#include "script_alloc.h"

#ifdef LD_BERRY_HOST
#define BACKEND_MALLOC(n)       malloc(n)
#define BACKEND_REALLOC(p, n)   realloc((p), (n))
#define BACKEND_FREE(p)         free(p)
#else
#include "esp_heap_caps.h"
#define BACKEND_CAPS            (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define BACKEND_MALLOC(n)       heap_caps_malloc((n), BACKEND_CAPS)
#define BACKEND_REALLOC(p, n)   heap_caps_realloc((p), (n), BACKEND_CAPS)
#define BACKEND_FREE(p)         heap_caps_free(p)
#endif

/* 16-byte header keeps the user pointer 16-byte aligned and remembers the block size (free() has no size). */
typedef union {
    size_t size;
    long double align_ld;
    void *align_p;
    long long align_ll;
    uint8_t pad[16];
} hdr_t;

static volatile size_t s_limit;
static volatile size_t s_headroom;   /* kept free for Berry's own garbage collector (see script_alloc_gc) */
static volatile int s_in_gc;
static volatile size_t s_used;
static volatile size_t s_peak;
static volatile size_t s_fail;
static volatile size_t s_stack_fail;
const char *volatile ld_stack_floor;   /* stack_low + reserve; allocations below it are refused (also read by be_assert) */
static void (*volatile s_trap)(int in_gc);

void script_alloc_set_limit(size_t bytes)
{
    size_t h = bytes / 32;
    s_headroom = h < 2048 ? 2048 : (h > 65536 ? 65536 : h);
    s_limit = bytes;
}

void script_alloc_gc(int active) { s_in_gc = active; }
size_t script_alloc_limit(void) { return s_limit; }
size_t script_alloc_used(void) { return s_used; }
size_t script_alloc_peak(void) { return s_peak; }
size_t script_alloc_failures(void) { return s_fail; }
size_t script_alloc_stack_refusals(void) { return s_stack_fail; }

void script_alloc_set_stack_guard(const void *stack_low, size_t reserve)
{
    ld_stack_floor = stack_low ? (const char *)stack_low + reserve : NULL;
}

void script_alloc_set_stack_trap(void (*trap)(int in_gc)) { s_trap = trap; }

/* Called from be_assert() (berry_conf.h) when the stack is below the floor. Inside the garbage collector (a deinit
 * run by a collection) the trap is told so: an exception cannot be unwound there, the collector's state is not
 * consistent, so the VM is stopped hard and discarded instead. */
void ld_be_stack_trap(void)
{
    s_stack_fail++;
    if (s_trap) {
        s_trap(s_in_gc);   /* does not return when it raises / aborts */
    }
}

/* The stack grows downwards on every target we build for (x86-64 host, RISC-V). */
static int stack_ok(void)
{
    const char *floor_ = ld_stack_floor;
    if (floor_ && (const char *)__builtin_frame_address(0) < floor_) {
        s_stack_fail++;
        return 0;
    }
    return 1;
}

static void account(size_t add, size_t sub)
{
    size_t u = s_used + add - sub;
    s_used = u;
    if (u > s_peak) {
        s_peak = u;
    }
}

/* total = user size + header; false if it would overflow or exceed the cap (replacing `old` bytes). */
static int fits(size_t size, size_t old, size_t *total)
{
    if (size > SIZE_MAX - sizeof(hdr_t)) {
        return 0;
    }
    *total = size + sizeof(hdr_t);
    size_t limit = s_limit;
    if (limit && !s_in_gc && limit > 4 * s_headroom) {
        limit -= s_headroom;    /* the script may not eat the memory the GC needs to free it again */
    }
    return !(limit && s_used - old + *total > limit);
}

void *ld_be_malloc(size_t size)
{
    size_t total;
    if (!stack_ok() || !fits(size, 0, &total)) {
        s_fail++;
        return NULL;
    }
    hdr_t *h = BACKEND_MALLOC(total);
    if (!h) {
        s_fail++;
        return NULL;
    }
    h->size = size;
    account(total, 0);
    return h + 1;
}

void ld_be_free(void *ptr)
{
    if (!ptr) {
        return;
    }
    hdr_t *h = (hdr_t *)ptr - 1;
    size_t total = h->size + sizeof(hdr_t);
    BACKEND_FREE(h);
    account(0, total);
}

void *ld_be_realloc(void *ptr, size_t size)
{
    if (!ptr) {
        return ld_be_malloc(size);
    }
    if (size == 0) {
        ld_be_free(ptr);
        return NULL;
    }
    hdr_t *h = (hdr_t *)ptr - 1;
    size_t old = h->size + sizeof(hdr_t);
    size_t total;
    if ((size > h->size && !stack_ok()) || !fits(size, old, &total)) {
        s_fail++;
        return NULL;
    }
    hdr_t *n = BACKEND_REALLOC(h, total);
    if (!n) {
        s_fail++;
        return NULL;
    }
    n->size = size;
    account(total, old);
    return n + 1;
}
