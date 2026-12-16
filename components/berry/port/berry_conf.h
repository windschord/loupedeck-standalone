/*
 * Berry configuration for loupedeck-standalone (ESP32-P4, Berry v1.1.0).
 *
 * Differences from berry/default/berry_conf.h:
 *  - NO file system / os / sys / shared-library / bytecode load+save: scripts never touch files
 *    directly. The firmware reads the .be files in /data/scripts itself and feeds the source with be_loadbuffer().
 *  - VM heap goes through ld_be_malloc/free/realloc (PSRAM first, internal RAM as fallback).
 *  - The observability hook (BE_USE_PERF_COUNTERS) is on: components/script uses the VM heartbeat to
 *    abort runaway scripts (infinite loops).
 *
 * LD_BERRY_HOST is defined by the host-side smoke test (components/script/test): plain libc malloc.
 */
#ifndef BERRY_CONF_H
#define BERRY_CONF_H

#include <assert.h>
#include <stddef.h>

#ifndef BE_DEBUG
#define BE_DEBUG                        0
#endif

#define BE_INTGER_TYPE                  2   /* 64-bit integers (ms timestamps do not wrap) */
#define BE_USE_SINGLE_FLOAT             0
#define BE_USE_PRECOMPILED_OBJECT       1
#define BE_DEBUG_RUNTIME_INFO           1   /* line numbers in error messages */
#define BE_DEBUG_VAR_INFO               0

/* Observability: VM heartbeat every 2^(BE_VM_OBSERVABILITY_SAMPLING-1) instructions (~16k here).
 * script_vm.c checks a wall-clock budget in the heartbeat and raises "timeout_error". */
#define BE_USE_PERF_COUNTERS            1
#define BE_VM_OBSERVABILITY_SAMPLING    15

#define BE_STACK_TOTAL_MAX              8000    /* values (16 bytes each) -> ~128KB max script stack */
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
#ifndef LD_BERRY_HOST
void *ld_be_malloc(size_t size);
void ld_be_free(void *ptr);
void *ld_be_realloc(void *ptr, size_t size);
#define BE_EXPLICIT_MALLOC              ld_be_malloc
#define BE_EXPLICIT_FREE                ld_be_free
#define BE_EXPLICIT_REALLOC             ld_be_realloc
#else
#define BE_EXPLICIT_MALLOC              malloc
#define BE_EXPLICIT_FREE                free
#define BE_EXPLICIT_REALLOC             realloc
#endif

#define be_assert(expr)                 assert(expr)

#endif
