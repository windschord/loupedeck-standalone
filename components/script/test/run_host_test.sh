#!/bin/sh
# Host-side tests for the Berry integration (no ESP-IDF needed).
# Mirrors the firmware build: copy berry/src, generate constant tables with coc, compile with the same
# berry_conf.h (LD_BERRY_HOST only swaps the PSRAM backend of the capped allocator for libc malloc), then run
#   host_smoke      Berry snippets against stubbed ld/net modules (behaviour of the modules, README examples)
#   host_gate       generation stamps / MQTT gate / on_page snapshot / script quota (script_gate.c), every interleaving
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

cov=0
[ "${COVERAGE:-0}" = 1 ] && cov=1
# No path is ever kept in a string list (a path with spaces would be split): the paths of our sources are written
# out in the cc command lines below, the Berry objects are picked up with a glob, flags travel as "$@".

# build_variant <name> [extra cc flags for Berry + ours, one word each]
build_variant() {
    name=$1; shift
    mkdir -p "$out/$name"
    rm -f "$out/$name"/*.o
    for f in "$out"/src/*.c; do
        cc -std=gnu99 -O1 -w "$@" -DLD_BERRY_HOST -I"$conf" -I"$out/src" -c "$f" -o "$out/$name/$(basename "$f").o"
    done
    # our code: warning-free
    [ "$cov" = 1 ] && set -- "$@" --coverage -O0
    for t in host_smoke host_hardening; do
        pt=""
        wf=""
        [ "$t" = host_hardening ] && { pt="-pthread"; wf="-Wl,--wrap=free"; }
        cc -std=gnu99 -O1 -Wall -Wextra -Werror -DLD_BERRY_HOST -I"$conf" -I"$out/src" -I"$here/.." "$@" ${pt:+"$pt"} \
            "$here/$t.c" "$here/../script_vm.c" "$here/../script_mods.c" "$here/../script_alloc.c" \
            "$here/../script_logbuf.c" "$here/../script_safe.c" "$out/$name"/*.o -lm ${wf:+"$wf"} -o "$out/$name/$t"
    done
    # generation gates: pure logic, no Berry
    cc -std=gnu99 -O1 -Wall -Wextra -Werror -I"$here/.." "$@" "$here/host_gate.c" "$here/../script_gate.c" -o "$out/$name/host_gate"
}

echo "== plain build"
build_variant plain
"$out/plain/host_smoke"
echo "== hardening (32KB pthread stack, stack high-water measured)"
"$out/plain/host_hardening"
echo "== generation gates (config / VM stamps, MQTT, on_page, quota)"
"$out/plain/host_gate"

if [ "${ASAN:-1}" = 1 ]; then
    echo "== AddressSanitizer + UBSan build"
    build_variant asan -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -g
    export ASAN_OPTIONS=detect_leaks=1:abort_on_error=0
    "$out/asan/host_smoke"
    HARDENING_STACK_KB=128 "$out/asan/host_hardening"
    "$out/asan/host_gate"
fi
