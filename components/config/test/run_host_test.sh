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
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/stubs" -I"$here/.." -I"$here/../../storage/include" \
   "$here/test_history.c" "$here/../config_history.c" "$here/../../storage/storage_fs.c" \
   "$here/../../storage/test/storage_stubs.c" -o "$out/test_history"
"$out/test_history"
cj=${CJSON_DIR:-}
[ -z "$cj" ] && [ -f "${IDF_PATH:-/opt/esp-idf}/components/json/cJSON/cJSON.c" ] && cj=${IDF_PATH:-/opt/esp-idf}/components/json/cJSON
if [ -n "$cj" ]; then
    cjflags="-I$cj"   # vendored cJSON is third-party code: compiled without -Werror below
    cc -std=gnu99 $flags -w -I"$cj" -c "$cj/cJSON.c" -o "$out/cJSON.o"
    cjobj="$out/cJSON.o"; cjlib=""
else
    cjflags="-I/usr/include/cjson"; cjobj=""; cjlib="-lcjson"
fi
# Every path is quoted as ONE argument (the checkout / output / cJSON directories may contain blanks); $flags holds only our own
# blank-free option words.
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/stubs" -I"$here/../include" -I"$here/../../script/include" -I"$here/../../storage/include" -I"$here/../../render/include" "$cjflags" \
   "$here/test_config.c" "$here/../config_validate.c" "$here/../../render/builtin_icons.c" "$here/../../render/builtin_icons_data.c" "$here/../../storage/storage_fs.c" \
   "$here/../../storage/test/storage_stubs.c" $cjobj $cjlib -o "$out/test_config"
"$out/test_config"
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/stubs" -I"$here/../../script" -I"$here/../../script/include" -I"$here/../../storage/include" "$cjflags" \
   "$here/test_script_data.c" "$here/../../storage/storage_fs.c" \
   "$here/../../storage/test/storage_stubs.c" -o "$out/test_script_data"
"$out/test_script_data"
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/stubs" -I"$here/.." "$cjflags" \
   "$here/test_format.c" "$here/../config_format.c" $cjobj $cjlib -o "$out/test_format"
"$out/test_format"
# config.c at boot, as a normal and as a test build. Without --coverage: this is about what happens to the files at boot, and most
# of config.c (accessors for the UI) would only dilute the report (scripts/host_coverage.sh).
sflags=""
[ "${SANITIZE:-0}" = 1 ] && sflags="-fsanitize=address,undefined -fno-sanitize-recover=all -g"
plainobj=""     # cJSON.o may be built with --coverage
if [ -n "$cj" ]; then
    # shellcheck disable=SC2086
    cc -std=gnu99 $sflags -w -I"$cj" -c "$cj/cJSON.c" -o "$out/cJSON_plain.o"
    plainobj="$out/cJSON_plain.o"
fi
# test_fsync(): the test decides when the card stops storing data.
for def in LDP_NORMAL_BUILD CONFIG_LDP_TEST_DEFAULTS; do
    # shellcheck disable=SC2086
    cc -std=gnu99 $sflags "-D$def" -Dfsync=test_fsync -Wall -Wextra -Werror -I"$here/stubs" -I"$here/../include" -I"$here/.." -I"$here/../../script/include" -I"$here/../../storage/include" "$cjflags" \
       "$here/test_keep_settings.c" "$here/../config_validate.c" "$here/../config_format.c" "$here/../config_history.c" "$here/../../storage/storage_fs.c" \
       "$here/../../storage/test/storage_stubs.c" $plainobj $cjlib -o "$out/test_keep_settings"
    "$out/test_keep_settings"
done
