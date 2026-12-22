#!/bin/sh
# Host tests for components/pclink (crypto, WebSocket framing, protocol, pairing record, ui reassembly, interop vectors from
# pc-agent's ldp-protocol). No ESP-IDF needed, only a cJSON: ESP-IDF's copy (/opt/esp-idf or $IDF_PATH), $CJSON_DIR (dir holding
# cJSON.c/.h), or the system libcjson-dev.
# Usage: run_host_test.sh [outdir]; COVERAGE=1 adds --coverage; SANITIZE=1 adds ASan+UBSan (+ leak check).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$(mktemp -d)}
mkdir -p "$out"
flags="-DPL_CRYPTO_FAULT_INJECT"   # host-only fault hooks of the portable crypto (pl_fault_hmac / pl_fault_x25519)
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
src="$here/.."
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$src/include" -I"$here/../../config/test/stubs" -I"$here/../../storage/include" $cjflags \
   "$here/test_main.c" "$here/test_pclink_basic.c" "$here/test_pclink_proto.c" \
   "$src/pl_crypto.c" "$src/pl_proto.c" "$src/pl_ws.c" "$src/pl_token.c" "$src/pl_ui.c" "$src/pl_core.c" \
   "$here/../../storage/storage_fs.c" "$here/../../storage/test/storage_stubs.c" $cjobj $cjlib -lm -o "$out/test_pclink"
"$out/test_pclink" "$here/fixtures/vectors.txt"
