#!/bin/sh
# Host test of nvs_keep.c and nvs_save.c with the real NVS library of ESP-IDF on a flash in RAM (power cuts and write errors at every step).
# It needs the ESP-IDF sources, so it runs in the firmware job of CI. Usage: IDF_PATH=... run_host_test.sh [outdir]; SANITIZE=1.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$(mktemp -d)}
mkdir -p "$out"
nvs=${IDF_PATH:?ESP-IDF is needed}/components/nvs_flash
flags="-g -O1"
[ "${SANITIZE:-0}" = 1 ] && flags="$flags -fsanitize=address,undefined -fno-sanitize-recover=all"
objs=""
for f in nvs_api nvs_item_hash_list nvs_page nvs_pagemanager nvs_storage nvs_handle_simple nvs_handle_locked nvs_partition \
         nvs_partition_lookup nvs_partition_manager nvs_types nvs_platform no_encryption; do
    src="$nvs/src/$f.cpp"
    [ "$f" = no_encryption ] && src="$here/stubs/$f.cpp"
    # shellcheck disable=SC2086
    c++ -std=gnu++20 $flags -w -DLINUX_TARGET -DNO_DEBUG_STORAGE -I"$here/stubs" -I"$nvs/include" -I"$nvs/private_include" -I"$nvs/src" \
        -c "$src" -o "$out/$f.o"
    objs="$objs $out/$f.o"
done
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/stubs" -I"$here/../include" -I"$nvs/include" -Dcalloc=test_calloc -c "$here/../nvs_keep.c" -o "$out/nvs_keep.o"
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/stubs" -I"$here/../include" -I"$nvs/include" -Dcalloc=test_calloc -c "$here/../nvs_save.c" -o "$out/nvs_save.o"
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/stubs" -I"$here/../include" -I"$nvs/include" -c "$here/test_nvs_keep.c" -o "$out/test.o"
# shellcheck disable=SC2086
wrap=
for f in read read_raw write write_raw erase_range; do wrap="$wrap -Wl,--wrap=esp_partition_$f"; done     # as in CMakeLists.txt
# shellcheck disable=SC2086
c++ $flags $wrap "$out/test.o" "$out/nvs_keep.o" "$out/nvs_save.o" $objs -o "$out/test_nvs_keep"
n=0
pids=""
while [ $n -lt 24 ]; do     # the tests of main()
    "$out/test_nvs_keep" $n > "$out/$n.log" 2>&1 &
    pids="$pids $!"
    n=$((n + 1))
done
bad=0
for p in $pids; do
    wait "$p" || bad=1
done
cat "$out"/[0-9]*.log
if "$out/test_nvs_keep" $n; then
    echo "there are more tests than this script runs"; bad=1
fi
exit $bad
