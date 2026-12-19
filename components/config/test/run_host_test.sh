#!/bin/sh
# Host tests for components/config (validation, parsers, name rules, JSON depth guard). No ESP-IDF needed, only a
# cJSON: ESP-IDF's copy (/opt/esp-idf or $IDF_PATH), $CJSON_DIR (dir holding cJSON.c/.h), or the system libcjson-dev.
# Usage: run_host_test.sh [outdir]; COVERAGE=1 adds --coverage; SANITIZE=1 adds ASan+UBSan.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$(mktemp -d)}
mkdir -p "$out"
flags=""
[ "${COVERAGE:-0}" = 1 ] && flags="$flags --coverage -O0"
[ "${SANITIZE:-0}" = 1 ] && flags="$flags -fsanitize=address,undefined -fno-sanitize-recover=all -g"
cj=${CJSON_DIR:-}
[ -z "$cj" ] && [ -f "${IDF_PATH:-/opt/esp-idf}/components/json/cJSON/cJSON.c" ] && cj=${IDF_PATH:-/opt/esp-idf}/components/json/cJSON
# Every path is quoted as ONE argument (the checkout / output / cJSON directories may contain blanks); $flags holds only our own
# blank-free option words.
# shellcheck disable=SC2086
if [ -n "$cj" ]; then
    # vendored cJSON is third-party code: compiled without -Werror
    cc -std=gnu99 $flags -w -I"$cj" -c "$cj/cJSON.c" -o "$out/cJSON.o"
    cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/stubs" -I"$here/../include" -I"$here/../../script/include" -I"$cj" \
       "$here/test_config.c" "$here/../config_validate.c" "$out/cJSON.o" -o "$out/test_config"
else
    cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/stubs" -I"$here/../include" -I"$here/../../script/include" -I/usr/include/cjson \
       "$here/test_config.c" "$here/../config_validate.c" -lcjson -o "$out/test_config"
fi
"$out/test_config"
