#pragma once
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Start the HTTP server (port 80): REST API + embedded editor. */
esp_err_t webui_start(void);

#ifdef __cplusplus
}
#endif
