#pragma once
#include <stdlib.h>
typedef struct { int taken; } StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *b) { b->taken = 0; return b; }
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { return calloc(1, sizeof(StaticSemaphore_t)); }
static inline void xSemaphoreTake(SemaphoreHandle_t s, unsigned wait) { (void)wait; assert(s && !s->taken); s->taken = 1; }
static inline void xSemaphoreGive(SemaphoreHandle_t s) { assert(s && s->taken); s->taken = 0; }
