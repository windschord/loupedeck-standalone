#include <string.h>
#include "builtin_icons.h"

const builtin_icon_t *builtin_icon_find(const char *name)
{
    int lo = 0, hi = name ? BUILTIN_ICON_COUNT - 1 : -1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        const int c = strcmp(name, BUILTIN_ICONS[mid].name);
        if (c == 0) {
            return &BUILTIN_ICONS[mid];
        }
        if (c < 0) {
            hi = mid - 1;
        } else {
            lo = mid + 1;
        }
    }
    return NULL;
}

void builtin_icon_expand(const uint8_t *mask, int size, uint8_t *out)
{
    for (int i = 0; i < size * size; i += 2) {
        out[i] = (uint8_t)((mask[i / 2] >> 4) * 17);
        out[i + 1] = (uint8_t)((mask[i / 2] & 15) * 17);
    }
}
