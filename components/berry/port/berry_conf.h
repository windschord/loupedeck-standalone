/*
 * Berry configuration for loupedeck-standalone (ESP32-P4, Berry master 9f6fbc9, see components/berry/CMakeLists.txt).
 *
 * Differences from berry/default/berry_conf.h:
 *  - NO file system / os / sys / shared-library / bytecode load+save: scripts never touch files
 *    directly. The firmware reads the .be files in /data/scripts itself and feeds the source with be_loadbuffer().
 *  - VM heap goes through ld_be_malloc/free/realloc (components/script/script_alloc.c): PSRAM only, with a
 *    hard byte cap (CONFIG_LDP_SCRIPT_HEAP_MAX_KB); NULL on exhaustion makes Berry raise memory_error.
 *  - The observability hook (BE_USE_PERF_COUNTERS) is on: components/script uses the VM heartbeat to
 *    abort runaway scripts (infinite loops).
 *
 * LD_BERRY_HOST is defined by the host-side tests (components/script/test): the same capped allocator, backed by
 * libc malloc.
 */
#ifndef BERRY_CONF_H
#define BERRY_CONF_H

#include <assert.h>
#include <stddef.h>

/* 1 only to make Berry use the be_assert() below (with BE_DEBUG 0, berry.h turns every be_assert into nothing) and the
 * be_incrtop() function: both are used as a C-stack probe, see be_assert. The asserts themselves are not evaluated. */
#ifndef BE_DEBUG
#define BE_DEBUG                        1
#endif

#define BE_INTGER_TYPE                  2   /* 64-bit integers (ms timestamps do not wrap) */
#define BE_USE_SINGLE_FLOAT             0
#define BE_USE_PRECOMPILED_OBJECT       1
#define BE_DEBUG_SOURCE_FILE            1
#define BE_DEBUG_RUNTIME_INFO           1   /* line numbers in error messages */
#define BE_DEBUG_VAR_INFO               0

/* Observability: VM heartbeat every 2^(BE_VM_OBSERVABILITY_SAMPLING-1) instructions (~16k here).
 * script_vm.c checks a wall-clock budget in the heartbeat and raises "timeout_error". */
#define BE_USE_PERF_COUNTERS            1
#define BE_VM_OBSERVABILITY_SAMPLING    15

/* Berry value stack (heap, 16 bytes per value), bounds plain Berry recursion (raises "stack overflow").
 * It does NOT bound C recursion (tostring/json/== on nested data): that is guarded by the allocator's stack check
 * (components/script/script_alloc.c; plus the be_assert probe below for recursion that does not allocate) and the ld.include nesting cap, proven by test/host_hardening.c on a 32KB stack. */
#define BE_STACK_TOTAL_MAX              8000
#define BE_MAX_PARSER_DEPTH             25      /* compiler recursion (nested expressions/blocks) */
#define BE_BYTES_MAX_SIZE               (16 * 1024)
#define BE_STACK_FREE_MIN               10
#define BE_STACK_START                  50
#define BE_CONST_SEARCH_SIZE            50
#define BE_USE_STR_HASH_CACHE           0

#define BE_USE_FILE_SYSTEM              0
#define BE_USE_SCRIPT_COMPILER          1
#define BE_USE_BYTECODE_SAVER           0
#define BE_USE_BYTECODE_LOADER          0
#define BE_USE_SHARED_LIB               0
#define BE_USE_OVERLOAD_HASH            1
#define BE_USE_DEBUG_HOOK               0
#define BE_USE_DEBUG_GC                 0
#define BE_USE_DEBUG_STACK              0

#define BE_USE_STRING_MODULE            1
#define BE_USE_JSON_MODULE              1
#define BE_USE_MATH_MODULE              1
#define BE_USE_TIME_MODULE              1
#define BE_USE_OS_MODULE                0
#define BE_USE_GLOBAL_MODULE            1
#define BE_USE_SYS_MODULE               0
#define BE_USE_DEBUG_MODULE             0
#define BE_USE_GC_MODULE                1
#define BE_USE_SOLIDIFY_MODULE          0
#define BE_USE_INTROSPECT_MODULE        1
#define BE_USE_STRICT_MODULE            1

#define BE_EXPLICIT_ABORT               abort
#define BE_EXPLICIT_EXIT                exit
void *ld_be_malloc(size_t size);
void ld_be_free(void *ptr);
void *ld_be_realloc(void *ptr, size_t size);
#define BE_EXPLICIT_MALLOC              ld_be_malloc
#define BE_EXPLICIT_FREE                ld_be_free
#define BE_EXPLICIT_REALLOC             ld_be_realloc

/* C-stack probe for recursion that never allocates (list ==/!= on nested lists; json.dump is bounded in script_mods.c).
 * Berry's list_equal recurses be_iseq -> be_vm_iseq -> object_eqop -> be_dofunc -> m_equal -> list_equal once per
 * nesting level, with no allocation, so the allocator's stack check (script_alloc.c) never runs. The only hook the
 * pinned Berry offers on that path without patching it is the be_assert() at the top of equal_rule() in be_vm.c, so
 * BE_DEBUG is 1 (berry.h otherwise turns every be_assert into nothing) and be_assert() probes the stack for exactly
 * that assertion. Throwing is only safe there: it is before any state change, whereas other asserts (e.g. be_incrtop()
 * inside be_list_new()) sit where object invariants are momentarily broken. The comparison of the assertion text is
 * folded away at compile time; test/host_hardening.c fails if a Berry update renames it. The asserted expressions
 * are not evaluated (no assert() aborts in the firmware). Floor = stack_low + reserve (script_alloc_set_stack_guard),
 * NULL = guard off. */
extern const char *volatile ld_stack_floor;
void ld_be_stack_trap(void);
#define be_assert(expr) \
    do { \
        (void)sizeof(expr); \
        if (__builtin_strcmp(#expr, "!var_isstatic(a)") == 0) { \
            const char *ld_fl_ = ld_stack_floor; \
            if (ld_fl_ && (const char *)__builtin_frame_address(0) < ld_fl_) { \
                ld_be_stack_trap(); \
            } \
        } \
    } while (0)

#endif
