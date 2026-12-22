#!/bin/sh
# Host tests for components/storage. Usage: run_host_test.sh [outdir]; SANITIZE=1 adds ASan+UBSan, COVERAGE=1 --coverage.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$(mktemp -d)}
mkdir -p "$out"
flags=""
[ "${COVERAGE:-0}" = 1 ] && flags="$flags --coverage -O0"
[ "${SANITIZE:-0}" = 1 ] && flags="$flags -fsanitize=address,undefined -fno-sanitize-recover=all -g"
# storage_fs.c runs against fat_* wrappers (test_fat.h) that behave like FatFs and can "cut the power" at any step
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -include "$here/test_fat.h" \
   -Dfopen=fat_fopen -Dfsync=fat_fsync -Dftruncate=fat_ftruncate -Dunlink=fat_unlink \
   -I"$here/../../config/test/stubs" -I"$here/../include" -c "$here/../storage_fs.c" -o "$out/storage_fs.o"
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../../config/test/stubs" -I"$here/../include" -I"$here/.." \
   "$here/test_storage.c" "$here/../sd_message.c" "$here/../storage_autosave.c" "$out/storage_fs.o" -o "$out/test_storage"
"$out/test_storage"
