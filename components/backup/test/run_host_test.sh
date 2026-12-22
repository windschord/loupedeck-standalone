#!/bin/sh
# Host tests for components/backup/backup_core.c (settings backup: base64, credentials JSON, plain / encrypted envelope).
# No ESP-IDF needed, only a cJSON: ESP-IDF's copy ($IDF_PATH), $CJSON_DIR (dir holding cJSON.c/.h), or the system libcjson-dev.
# The AES-256-GCM backend is a test-only reference implementation (aead_host.c); PBKDF2 / random come from the auth host backend.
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
inc="-I$here/../include -I$here/../../services/include -I$here/../../auth/include"
srcs="$here/test_backup.c $here/aead_host.c $here/../backup_core.c $here/../../services/svc_core.c $here/../../auth/test/auth_crypto_host.c"
# shellcheck disable=SC2086
if [ -n "$cj" ]; then
    # vendored cJSON is third-party code: compiled without -Werror
    cc -std=gnu99 $flags -w -I"$cj" -c "$cj/cJSON.c" -o "$out/cJSON.o"
    cc -std=gnu99 -D_GNU_SOURCE $flags -Wall -Wextra -Werror $inc -I"$cj" $srcs "$out/cJSON.o" -lm -o "$out/test_backup"
else
    cc -std=gnu99 -D_GNU_SOURCE $flags -Wall -Wextra -Werror $inc -I/usr/include/cjson $srcs -lcjson -lm -o "$out/test_backup"
fi
"$out/test_backup"
