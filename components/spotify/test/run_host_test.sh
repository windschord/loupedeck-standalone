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
# Every path is quoted as ONE argument (the checkout / output / cJSON directories may contain blanks); $flags holds only our own
# blank-free option words.
# shellcheck disable=SC2086
if [ -n "$cj" ]; then
    # vendored cJSON is third-party code: compiled without -Werror
    cc -std=gnu99 $flags -w -I"$cj" -c "$cj/cJSON.c" -o "$out/cJSON.o"
    cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../include" -I"$here/../../render/include" -I"$here/../../services/include" -I"$cj" \
       "$here/test_spotify_core.c" "$here/../spotify_core.c" "$here/../../services/svc_core.c" "$here/../../services/svc_img_core.c" "$out/cJSON.o" -lm -o "$out/test_spotify_core"
    cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../include" -I"$here/../../render/include" -I"$here/../../services/include" -I"$cj" \
       "$here/test_spotify_view_core.c" "$here/../../render/builtin_icons.c" "$here/../../render/builtin_icons_data.c" "$here/../spotify_view_core.c" "$here/../spotify_core.c" "$here/../../services/svc_core.c" "$here/../../services/svc_img_core.c" "$out/cJSON.o" -lm -o "$out/test_spotify_view_core"
    cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../include" -I"$here/../../render/include" -I"$here/../../services/include" -I"$cj" \
       "$here/describe_cli.c" "$here/../spotify_core.c" "$here/../../services/svc_core.c" "$here/../../services/svc_img_core.c" "$out/cJSON.o" -lm -o "$out/describe_cli"
else
    cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../include" -I"$here/../../render/include" -I"$here/../../services/include" -I/usr/include/cjson \
       "$here/test_spotify_core.c" "$here/../spotify_core.c" "$here/../../services/svc_core.c" "$here/../../services/svc_img_core.c" -lcjson -lm -o "$out/test_spotify_core"
    cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../include" -I"$here/../../render/include" -I"$here/../../services/include" -I/usr/include/cjson \
       "$here/test_spotify_view_core.c" "$here/../../render/builtin_icons.c" "$here/../../render/builtin_icons_data.c" "$here/../spotify_view_core.c" "$here/../spotify_core.c" "$here/../../services/svc_core.c" "$here/../../services/svc_img_core.c" -lcjson -lm -o "$out/test_spotify_view_core"
    cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../include" -I"$here/../../render/include" -I"$here/../../services/include" -I/usr/include/cjson \
       "$here/describe_cli.c" "$here/../spotify_core.c" "$here/../../services/svc_core.c" "$here/../../services/svc_img_core.c" -lcjson -lm -o "$out/describe_cli"
fi
"$out/test_spotify_core"
"$out/test_spotify_view_core"
# the tests of the Web UI in a browser run with the operations of this firmware
"$out/describe_cli" > "$out/services.json"
cmp "$out/services.json" "$here/../../webui/test/browser/services.json" || { echo "components/webui/test/browser/services.json is not what the firmware describes: copy $out/services.json there"; exit 1; }
