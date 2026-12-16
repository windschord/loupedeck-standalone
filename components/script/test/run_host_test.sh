#!/bin/sh
# Host-side tests for the Berry integration (no ESP-IDF needed).
# Mirrors the firmware build: copy berry/src, generate constant tables with coc, compile with the same
# berry_conf.h (LD_BERRY_HOST only swaps the PSRAM backend of the capped allocator for libc malloc), then run
#   host_smoke      Berry snippets against stubbed ld/net modules (behaviour of the modules, README examples)
#   host_hardening  malicious/broken scripts (include/tostring recursion, deep json, memory growth, missing args,
#                   swallowed timeouts) on a pthread with the firmware's stack size, plus the pure helpers
#                   (allocator, log ring, safe mode)
# Usage: run_host_test.sh [outdir]       env: COVERAGE=1 (gcov, our sources only), ASAN=0 (skip the ASan pass)
# The hardening test is run twice: plain (-O1, stack high-water mark measured on a 32KB stack) and with
# AddressSanitizer + UBSan (memory safety; ASan frames are larger, so it runs on a 4x bigger stack).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
berry="$root/components/berry/berry"
conf="$root/components/berry/port"
out=${1:-$(mktemp -d)}
[ -f "$berry/src/berry.h" ] || { echo "Berry submodule missing: git submodule update --init --recursive" >&2; exit 2; }
rm -rf "$out/src" "$out/generate"
mkdir -p "$out/generate"
cp -r "$berry/src" "$out/src"
python3 "$berry/tools/coc/coc" -o "$out/generate" "$out/src" -c "$conf/berry_conf.h" 2>/dev/null

cov=""
[ "${COVERAGE:-0}" = 1 ] && cov="--coverage -O0"
srcs="$here/../script_vm.c $here/../script_mods.c $here/../script_alloc.c $here/../script_logbuf.c $here/../script_safe.c"
ours="-std=gnu99 -O1 -Wall -Wextra -Werror -DLD_BERRY_HOST -I$conf -I$out/src -I$here/.."

# build_variant <name> <extra cc flags for Berry+ours>
build_variant() {
    name=$1; shift
    flags="$*"
    mkdir -p "$out/$name"
    objs=""
    for f in "$out"/src/*.c; do
        o="$out/$name/$(basename "$f").o"
        cc -std=gnu99 -O1 -w $flags -DLD_BERRY_HOST -I"$conf" -I"$out/src" -c "$f" -o "$o"
        objs="$objs $o"
    done
    # our code: warning-free
    for t in host_smoke host_hardening; do
        extra=""
        [ "$t" = host_hardening ] && extra="-pthread"
        cc $ours $cov $flags $extra "$here/$t.c" $srcs $objs -lm -o "$out/$name/$t"
    done
}

echo "== plain build"
build_variant plain ""
"$out/plain/host_smoke"
echo "== hardening (32KB pthread stack, stack high-water measured)"
"$out/plain/host_hardening"

if [ "${ASAN:-1}" = 1 ]; then
    echo "== AddressSanitizer + UBSan build"
    build_variant asan -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -g
    export ASAN_OPTIONS=detect_leaks=1:abort_on_error=0
    "$out/asan/host_smoke"
    HARDENING_STACK_KB=128 "$out/asan/host_hardening"
fi
