#!/bin/sh
# Host tests for components/services/svc_core.c (PKCE, pasted-URL parsing, action validation, JSON parsing).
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
    cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../include" -I"$cj" \
       "$here/test_svc_core.c" "$here/../svc_core.c" "$out/cJSON.o" -lm -o "$out/test_svc_core"
    cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../include" \
       "$here/test_svc_img_core.c" "$here/../svc_img_core.c" -o "$out/test_svc_img_core"
else
    cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../include" -I/usr/include/cjson \
       "$here/test_svc_core.c" "$here/../svc_core.c" -lcjson -lm -o "$out/test_svc_core"
    cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../include" \
       "$here/test_svc_img_core.c" "$here/../svc_img_core.c" -o "$out/test_svc_img_core"
fi
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../include" -I"$here/../../storage/include" -I"$here/../../config/test/stubs" \
   "$here/test_svc_img_card.c" "$here/../svc_img_card.c" -o "$out/test_svc_img_card"
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -pthread -I"$here/stubs_img" -I"$here/../include" -I"$here/.." -I"$here/../../config/test/stubs" ${cj:+-I"$cj"} \
   -I/usr/include/cjson "$here/test_svc_img.c" "$here/../svc_img_card.c" "$here/../svc_img_core.c" -o "$out/test_svc_img"
"$out/test_svc_core"
"$out/test_svc_img_core"
(cd "$out" && ./test_svc_img_card)
(cd "$out" && ./test_svc_img)
