#!/bin/sh
# Host tests for components/render: render_text.c (pure label helpers: glyph filtering, word fit) and the built-in icons. No ESP-IDF needed.
# Usage: run_host_test.sh [outdir]; COVERAGE=1 adds --coverage; SANITIZE=1 adds ASan+UBSan.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$(mktemp -d)}
mkdir -p "$out"
flags=""
[ "${COVERAGE:-0}" = 1 ] && flags="$flags --coverage -O0"
[ "${SANITIZE:-0}" = 1 ] && flags="$flags -fsanitize=address,undefined -fno-sanitize-recover=all -g"
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../include" "$here/test_render_text.c" "$here/../render_text.c" \
   "$here/../builtin_icons.c" "$here/../builtin_icons_data.c" -o "$out/test_render_text"
"$out/test_render_text"
