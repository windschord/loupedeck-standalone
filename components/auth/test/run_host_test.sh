#!/bin/sh
# Host tests for components/auth (auth_core.c, auth_store.c, auth_reset.c). No ESP-IDF needed.
# Usage: run_host_test.sh [outdir]; COVERAGE=1 adds --coverage; SANITIZE=1 adds ASan+UBSan.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$(mktemp -d)}
mkdir -p "$out"
flags=""
[ "${COVERAGE:-0}" = 1 ] && flags="$flags --coverage -O0"
[ "${SANITIZE:-0}" = 1 ] && flags="$flags -fsanitize=address,undefined -fno-sanitize-recover=all -g"
# shellcheck disable=SC2086
cc -std=gnu99 -D_GNU_SOURCE $flags -Wall -Wextra -Werror -I"$here/../include" \
   "$here/test_auth.c" "$here/auth_crypto_host.c" "$here/../auth_core.c" "$here/../auth_store.c" "$here/../auth_reset.c" -o "$out/test_auth"
"$out/test_auth"
# shellcheck disable=SC2086
cc -std=gnu99 -D_GNU_SOURCE $flags -Wall -Wextra -Werror -I"$here/../include" \
   "$here/test_auth_ops.c" "$here/auth_crypto_host.c" "$here/../auth_core.c" -o "$out/test_auth_ops"
"$out/test_auth_ops"
# auth_service.c with NVS in RAM: what is said when something cannot be saved. Without --coverage: most of the file is glue. The test
# puts itself in front of PBKDF2 to use fewer iterations (it sets and checks many passwords).
sflags="-O1"
[ "${SANITIZE:-0}" = 1 ] && sflags="-O1 -fsanitize=address,undefined -fno-sanitize-recover=all -g"
# shellcheck disable=SC2086
cc -std=gnu99 -D_GNU_SOURCE $sflags -Wall -Wextra -Werror -I"$here/../include" -c "$here/auth_crypto_host.c" -o "$out/crypto.o"
# shellcheck disable=SC2086
cc -std=gnu99 -D_GNU_SOURCE $sflags -Dauth_pbkdf2_sha256=test_pbkdf2 -Wall -Wextra -Werror -I"$here/stubs" -I"$here/../include" \
   -I"$here/../../nvskeep/include" -I"$here/../../config/test/stubs" "$here/test_auth_service.c" "$here/../auth_core.c" "$here/../auth_store.c" \
   "$here/../auth_reset.c" "$here/../auth_screen.c" "$out/crypto.o" -o "$out/test_auth_service"
"$out/test_auth_service"
