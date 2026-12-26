/* Host-test stub: strlcpy for the NVS library, where the C library has none */
#pragma once
#include <string.h>
static inline size_t nvs_test_strlcpy(char *d, const char *s, size_t n)
{
    size_t len = strlen(s);
    if (n) {
        size_t c = len < n ? len : n - 1;
        memcpy(d, s, c);
        d[c] = 0;
    }
    return len;
}
#define strlcpy nvs_test_strlcpy
