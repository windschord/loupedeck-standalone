#!/bin/sh
# Host tests for the pure part of components/actions (the values that arrive by MQTT). No ESP-IDF needed, only a cJSON: ESP-IDF's copy
# (/opt/esp-idf or $IDF_PATH), $CJSON_DIR (dir holding cJSON.c/.h), or the system libcjson-dev.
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
if [ -n "$cj" ]; then
    cjflags="-I$cj"   # vendored cJSON is third-party code: compiled without -Werror below
    # shellcheck disable=SC2086
    cc -std=gnu99 $flags -w -I"$cj" -c "$cj/cJSON.c" -o "$out/cJSON.o"
    cjobj="$out/cJSON.o"; cjlib=""
else
    cjflags="-I/usr/include/cjson"; cjobj=""; cjlib="-lcjson"
fi
# config_validate.c brings the nesting guard and the real rules of the "value" setting.
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/.." -I"$here/../../config/test/stubs" -I"$here/../../config/include" -I"$here/../../script/include" -I"$here/../../storage/include" "$cjflags" \
   "$here/test_mqtt_value.c" "$here/../mqtt_value.c" "$here/../../config/config_validate.c" "$here/../../storage/storage_fs.c" \
   "$here/../../storage/test/storage_stubs.c" $cjobj $cjlib -lm -o "$out/test_mqtt_value"
"$out/test_mqtt_value"
