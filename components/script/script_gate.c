#include <string.h>
#include "script_gate.h"

uint32_t script_gen_next(uint32_t g)
{
    return ++g == 0 ? 1 : g;
}

script_stamp_state_t script_stamp_check(script_stamp_t s, uint32_t cfg_now, uint32_t vm_now)
{
    if (s.vm != vm_now) {
        return SCRIPT_STAMP_STALE_VM;
    }
    if (s.cfg == 0 || s.cfg != cfg_now) {
        return SCRIPT_STAMP_STALE_CFG;
    }
    return SCRIPT_STAMP_FRESH;
}

script_stamp_state_t script_stamp_check_input(script_stamp_t s, uint32_t vm_now)
{
    return s.vm != vm_now ? SCRIPT_STAMP_STALE_VM : SCRIPT_STAMP_FRESH;
}

script_mqtt_verdict_t script_mqtt_verdict(uint32_t item_cfg, uint32_t cfg_now)
{
    return item_cfg != 0 && item_cfg == cfg_now ? SCRIPT_MQTT_WAIT : SCRIPT_MQTT_STALE;
}

bool script_page_notify_needed(bool only_if_changed, bool told_valid, const char *told_name, int told_idx,
                               const char *name, int idx)
{
    if (!only_if_changed || !told_valid) {
        return true;
    }
    return idx != told_idx || strcmp(name, told_name) != 0;
}

script_quota_t script_quota_check(size_t others_bytes, int others_count, size_t new_len, bool fs_free_known, uint64_t fs_free)
{
    if (others_count >= SCRIPT_STORE_MAX_FILES) {
        return SCRIPT_QUOTA_FILES;
    }
    if (others_bytes > SCRIPT_STORE_MAX_TOTAL || new_len > SCRIPT_STORE_MAX_TOTAL - others_bytes) {
        return SCRIPT_QUOTA_TOTAL;
    }
    /* the new file is written next to the old one (tmp + rename): its whole size is needed before the old one is freed */
    if (!fs_free_known || fs_free < (uint64_t)new_len + SCRIPT_FS_SLACK + SCRIPT_FS_RESERVE) {
        return SCRIPT_QUOTA_FLASH;
    }
    return SCRIPT_QUOTA_OK;
}
