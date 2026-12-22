#pragma once
#include "crashlog.h"
#define CRASH_MAGIC (0xC4A51000u ^ (uint32_t)sizeof(crash_ctx_t))   /* another layout is not trusted */
extern crash_ctx_t crash_rtc;
