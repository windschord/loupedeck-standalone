#pragma once
#include <stdio.h>
extern int g_checks, g_fail;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_fail++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
void run_basic_tests(void);
void run_proto_tests(const char *fixtures);
