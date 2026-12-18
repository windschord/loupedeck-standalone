#include <stdio.h>
#include "test_util.h"

int main(int argc, char **argv)
{
    const char *fx = argc > 1 ? argv[1] : "fixtures/vectors.txt";
    run_basic_tests();
    run_proto_tests(fx);
    printf("pclink: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
