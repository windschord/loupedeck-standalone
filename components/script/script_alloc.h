/*
 * Berry VM heap: counting allocator with a hard cap.
 *   - ESP32: PSRAM only (no internal-RAM fallback: a runaway script must not be able to starve the rest of the
 *     firmware of internal RAM). Host tests: libc malloc.
 *   - When the cap would be exceeded (or the backend fails) NULL is returned; Berry then raises memory_error in the
 *     script instead of aborting. The old block of a failed realloc stays valid.
 * Only the script task allocates (Berry VM), the getters may be read from anywhere.
 */
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Berry's BE_EXPLICIT_MALLOC/FREE/REALLOC (components/berry/port/berry_conf.h) */
void *ld_be_malloc(size_t size);
void ld_be_free(void *ptr);
void *ld_be_realloc(void *ptr, size_t size);

void script_alloc_set_limit(size_t bytes);   /* 0 = unlimited */
/* Berry's garbage collector allocates while collecting (e.g. the interned "deinit" string used to look up
 * destructors); if that fails mid-collection the GC is left halted forever. So ordinary allocations stop
 * `headroom` (limit/32, 2..64 KB) below the cap and only the GC (between BE_OBS_GC_START and _END) may use it. */
void script_alloc_gc(int active);
size_t script_alloc_limit(void);
size_t script_alloc_used(void);              /* live bytes incl. per-block header */
size_t script_alloc_peak(void);
size_t script_alloc_failures(void);
size_t script_alloc_stack_refusals(void);    /* allocations refused by the stack guard (a subset of failures) */
/* To be called right after the Berry VM was deleted: every block of that VM is freed by then, except the object that
 * upstream Berry orphans when a hard stop escapes an automatic collection inside be_newgcobj() (allocated, not yet
 * linked into the GC list; tracked in issue #30). Those bytes stay allocated on the device, so they remain in
 * script_alloc_used() and keep counting against the limit; script_alloc_orphaned() reports them. */
void script_alloc_vm_deleted(void);
size_t script_alloc_orphaned(void);          /* bytes still allocated although no VM is open (leaked orphans) */
#ifdef LD_BERRY_HOST
/** Host tests only: number of blocks that are still live (with no VM open: the orphans) and the size of the largest. */
size_t script_alloc_host_live(size_t *largest);
/** Host tests only: free every block that is still live. Call with no VM open, after checking script_alloc_host_live(). */
size_t script_alloc_host_reclaim(void);
#endif

/* C-stack guard. Berry recurses in C for tostring/json/compare of nested data, and an overflow is a crash, not an
 * exception. Those recursions allocate on every level, so the allocator doubles as a stack probe: while the
 * calling stack has less than `reserve` bytes left above `stack_low` (lowest address of the script task stack),
 * allocations fail and Berry raises memory_error, which unwinds the recursion cleanly. 0/NULL disables. */
void script_alloc_set_stack_guard(const void *stack_low, size_t reserve);
/* Recursion that does not allocate (list ==/!=, json.dump) is caught by a probe in Berry's be_assert() macro
 * (components/berry/port/berry_conf.h) that calls this trap when the stack is below the guard floor; the trap must
 * not return (script_vm.c raises memory_error). */
void script_alloc_set_stack_trap(void (*trap)(int in_gc));

#ifdef __cplusplus
}
#endif
