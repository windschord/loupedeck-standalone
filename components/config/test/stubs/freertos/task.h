#pragma once
#define pdPASS 1
#define pdMS_TO_TICKS(ms) (ms)
static inline void vTaskDelay(unsigned t) { (void)t; }
/* the test calls the body of the task itself */
__attribute__((unused)) static int g_task_result = pdPASS;
#define xTaskCreate(fn, name, stack, arg, prio, handle) ((void)(fn), (void)(name), (void)(arg), g_task_result)
