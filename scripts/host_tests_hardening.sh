#!/bin/sh
# Host tests for config validation / name rules / JSON depth guard and the web UI request guards (CSRF, bounded
# body reader, TTF check). Usage: host_tests_hardening.sh [outdir]; env: SANITIZE=1 (ASan+UBSan), COVERAGE=1.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$(mktemp -d)}
"$root/components/config/test/run_host_test.sh" "$out/config"
"$root/components/webui/test/run_host_test.sh" "$out/webui"
