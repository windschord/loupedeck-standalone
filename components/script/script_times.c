/* ESP-only. IDF v6 uses Picolibc, which has no times(): the libc stub always fails, so clock() (Berry
 * time.clock()) returned (clock_t)-1. Provide it from the monotonic esp_timer. Force-linked via "-u times"
 * in CMakeLists.txt so the libc stub (static archive) is not picked first. */
#include <sys/times.h>
#include <time.h>
#include "esp_timer.h"

clock_t times(struct tms *t)
{
    clock_t now = (clock_t)((esp_timer_get_time() * (int64_t)CLOCKS_PER_SEC) / 1000000);
    if (t) {
        t->tms_utime = now;
        t->tms_stime = 0;
        t->tms_cutime = 0;
        t->tms_cstime = 0;
    }
    return now;
}
