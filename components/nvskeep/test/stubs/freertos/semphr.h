/* Host-test stub: a mutex that notices when it is taken twice or never given back */
#pragma once
#include <assert.h>
#include "freertos/FreeRTOS.h"
typedef struct { int taken; } StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *b) { b->taken = 0; return b; }
static inline int xSemaphoreTake(SemaphoreHandle_t s, unsigned wait)
{
    assert(!s->taken || wait != portMAX_DELAY);     /* one task: it would wait for ever */
    return s->taken ? 0 : (s->taken = 1);
}
static inline int xSemaphoreGive(SemaphoreHandle_t s) { assert(s->taken); s->taken = 0; return 1; }
