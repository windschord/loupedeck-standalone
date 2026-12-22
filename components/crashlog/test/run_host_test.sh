#!/bin/sh
# Host tests for components/crashlog (crash_report.c). Usage: run_host_test.sh [outdir]; SANITIZE=1, COVERAGE=1.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$(mktemp -d)}
mkdir -p "$out"
flags=""
[ "${COVERAGE:-0}" = 1 ] && flags="$flags --coverage -O0"
[ "${SANITIZE:-0}" = 1 ] && flags="$flags -fsanitize=address,undefined -fno-sanitize-recover=all -g"
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../../config/test/stubs" -I"$here/../include" \
   "$here/test_crash.c" "$here/../crash_report.c" -o "$out/test_crash"
"$out/test_crash"
