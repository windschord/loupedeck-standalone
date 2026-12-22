/* Host-test stub: single-threaded, but a lock that is taken twice or used before it exists is an error. */
#pragma once
#include <assert.h>
#define portMAX_DELAY 0xffffffffu
