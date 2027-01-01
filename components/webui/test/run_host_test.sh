#!/bin/sh
# Host tests for components/webui/webui_util.c (body reader, CSRF guard). No ESP-IDF needed.
# Usage: run_host_test.sh [outdir]; COVERAGE=1 adds --coverage; SANITIZE=1 adds ASan+UBSan.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$(mktemp -d)}
mkdir -p "$out"
flags=""
[ "${COVERAGE:-0}" = 1 ] && flags="$flags --coverage -O0"
[ "${SANITIZE:-0}" = 1 ] && flags="$flags -fsanitize=address,undefined -fno-sanitize-recover=all -g"
# shellcheck disable=SC2086
cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/.." "$here/test_webui_util.c" "$here/../webui_util.c" -o "$out/test_webui_util"
"$out/test_webui_util"
# Action-form pure functions (embedded in www/index.html); skipped when node is not installed.
if command -v node >/dev/null 2>&1; then node "$here/test_action_form.js"; else echo "node not found: skipping test_action_form.js"; fi
# What the page says about the settings on the SD card (embedded in www/index.html); skipped when node is not installed.
if command -v node >/dev/null 2>&1; then node "$here/test_storage_msg.js"; else echo "node not found: skipping test_storage_msg.js"; fi
# Backup-file pure functions (embedded in www/index.html); skipped when node is not installed.
if command -v node >/dev/null 2>&1; then node "$here/test_backup_ui.js"; else echo "node not found: skipping test_backup_ui.js"; fi
# Backup and restore of the page (what is asked, order of the writes); skipped when node is not installed.
if command -v node >/dev/null 2>&1; then node "$here/test_backup_flow.js"; else echo "node not found: skipping test_backup_flow.js"; fi
# PC app: state and unlink; everything on the SD card erased (REQ-0055); skipped when node is not installed.
if command -v node >/dev/null 2>&1; then node "$here/test_pc_format_ui.js"; else echo "node not found: skipping test_pc_format_ui.js"; fi
# Login screen button (handler and style in www/index.html); skipped when node is not installed.
if command -v node >/dev/null 2>&1; then node "$here/test_auth_ui.js"; else echo "node not found: skipping test_auth_ui.js"; fi
# What can be assigned, and what putting it somewhere does to the settings (www/place.js); skipped when node is not installed.
if command -v node >/dev/null 2>&1; then node "$here/test_place.js"; else echo "node not found: skipping test_place.js"; fi
# Built-in icons (www/icons.js and the functions of www/index.html that use it); skipped when node is not installed.
if command -v node >/dev/null 2>&1; then node "$here/test_builtin_icons.js"; else echo "node not found: skipping test_builtin_icons.js"; fi
# Picture of the device: what is assigned is always shown (functions of www/index.html); skipped when node is not installed.
if command -v node >/dev/null 2>&1; then node "$here/test_preview.js"; else echo "node not found: skipping test_preview.js"; fi
# Size and line breaks of the labels: the page (www/index.html) and the firmware (render_text.c) come to the same result.
if command -v node >/dev/null 2>&1; then
    # shellcheck disable=SC2086
    cc -std=gnu99 $flags -Wall -Wextra -Werror -I"$here/../../render/include" "$here/label_fit_cli.c" "$here/../../render/render_text.c" -o "$out/label_fit_cli"
    node "$here/test_label_fit.js" "$out/label_fit_cli"
else echo "node not found: skipping test_label_fit.js"; fi
