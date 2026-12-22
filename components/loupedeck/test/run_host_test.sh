#!/bin/sh
# Host-side protocol test (no ESP-IDF needed). Usage: run_host_test.sh [outdir]; COVERAGE=1 adds --coverage.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$(mktemp -d)}
mkdir -p "$out"
cov=""
[ "${COVERAGE:-0}" = 1 ] && cov="--coverage -O0"
cc -std=gnu99 $cov -Wall -Wextra -Werror -I"$here/../include" \
   "$here/test_proto.c" "$here/../ld_proto.c" -o "$out/test_proto" -lm
"$out/test_proto"
