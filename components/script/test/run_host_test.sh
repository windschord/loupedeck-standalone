#!/bin/sh
# Host-side smoke test for the Berry integration (no ESP-IDF needed).
# Mirrors the firmware build: copy berry/src, generate constant tables with coc, compile with the same
# berry_conf.h (LD_BERRY_HOST swaps the PSRAM allocator for libc malloc), run snippets against stubbed ld/net.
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
objs=""
for f in "$out"/src/*.c; do
    cc -std=gnu99 -O1 -w -DLD_BERRY_HOST -I"$conf" -I"$out/src" -c "$f" -o "$out/$(basename "$f").o"
    objs="$objs $out/$(basename "$f").o"
done
# our code: warning-free. COVERAGE=1 instruments only our sources (Berry itself is not measured).
cov=""
[ "${COVERAGE:-0}" = 1 ] && cov="--coverage -O0"
cc -std=gnu99 -O1 $cov -Wall -Wextra -Werror -DLD_BERRY_HOST -I"$conf" -I"$out/src" -I"$here/.." \
   "$here/host_smoke.c" "$here/../script_vm.c" "$here/../script_mods.c" $objs -lm -o "$out/host_smoke"
"$out/host_smoke"
