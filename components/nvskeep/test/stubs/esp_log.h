/* Host-test stub: the arguments are checked, nothing is printed. */
#pragma once
#include <inttypes.h>
#include <stdio.h>
#define ESP_LOG_STUB(tag, ...) do { (void)(tag); if (0) printf(__VA_ARGS__); } while (0)
#define ESP_LOGE ESP_LOG_STUB
#define ESP_LOGW ESP_LOG_STUB
#define ESP_LOGI ESP_LOG_STUB
#define ESP_LOGD ESP_LOG_STUB
#define ESP_LOGV ESP_LOG_STUB
