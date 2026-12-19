#!/bin/sh
# Host tests for components/spotify/spotify_core.c (op/mode tables, URI normalisation, request bodies, JSON parsing).
# No ESP-IDF needed, only a cJSON: ESP-IDF's copy ($IDF_PATH), $CJSON_DIR (dir holding cJSON.c/.h), or the system libcjson-dev.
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
    cc -std=gnu99 $flags -w -I"$cj" -c "$cj/cJSON.c" -o "$out/cJSON.o"
    cjobj="$out/cJSON.o"; cjlib=""
else
    cjflags="-I/usr/include/cjson"; cjobj=""; cjlib="-lcjson"
fi
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../include" -I"$here/../../services/include" $cjflags \
   "$here/test_spotify_core.c" "$here/../spotify_core.c" "$here/../../services/svc_core.c" $cjobj $cjlib -lm -o "$out/test_spotify_core"
"$out/test_spotify_core"
