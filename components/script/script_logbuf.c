#include <string.h>
#include "script_logbuf.h"

static size_t copy_str(char *dst, const char *src, size_t n)
{
    size_t l = strlen(src);
    if (l >= n) {
        l = n - 1;
    }
    memcpy(dst, src, l);
    dst[l] = 0;
    return l;
}

void script_logbuf_push(script_logbuf_t *lb, uint32_t t_ms, const char *line)
{
    uint32_t seq = ++lb->seq;
    script_log_entry_t *e = &lb->e[seq % SCRIPT_LOG_ENTRIES];
    e->seq = seq;
    e->t_ms = t_ms;
    copy_str(e->msg, line, sizeof(e->msg));
}

uint32_t script_logbuf_first(const script_logbuf_t *lb, uint32_t since)
{
    uint32_t head = lb->seq;
    uint32_t oldest = head > SCRIPT_LOG_ENTRIES ? head - SCRIPT_LOG_ENTRIES + 1 : 1;
    if (since > head) {
        return oldest;          /* client is from before a restart: start over */
    }
    return since + 1 > oldest ? since + 1 : oldest;
}

bool script_logbuf_get(const script_logbuf_t *lb, uint32_t seq, script_log_entry_t *out)
{
    const script_log_entry_t *e = &lb->e[seq % SCRIPT_LOG_ENTRIES];
    if (e->seq != seq || seq == 0) {
        return false;
    }
    *out = *e;
    return true;
}
