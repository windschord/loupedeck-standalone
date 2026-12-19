#!/bin/sh
# Build and run all host tests with --coverage and produce gcovr reports in $1 (default: coverage/).
# Requires: gcc, python3, gcovr (pip install gcovr).
# Gate: exits non-zero if total line coverage is below LD_COV_MIN_LINE percent (measured on 2026-12-17: 94.1% over the then 6 files
# gcovr reports, listed per file in docs/TESTING.md section 3). Raise it when coverage improves; never lower it to make CI pass.
# script_store.c is only #included by test_config.c for script_name_valid(); it is not otherwise exercised on the host
# (LittleFS), so it stays out of the report instead of diluting it.
set -eu
LD_COV_MIN_LINE=${LD_COV_MIN_LINE:-92}
root=$(cd "$(dirname "$0")/.." && pwd)
cov=${1:-$root/coverage}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
rm -rf "$cov"; mkdir -p "$cov"
COVERAGE=1 "$root/components/loupedeck/test/run_host_test.sh" "$work/proto"
COVERAGE=1 ASAN=0 "$root/components/script/test/run_host_test.sh" "$work/script"
COVERAGE=1 "$root/components/config/test/run_host_test.sh" "$work/config"
COVERAGE=1 "$root/components/services/test/run_host_test.sh" "$work/services"
COVERAGE=1 "$root/components/spotify/test/run_host_test.sh" "$work/spotify"
COVERAGE=1 "$root/components/render/test/run_host_test.sh" "$work/render"
# Berry upstream sources are copied under $work/script/src and are not instrumented; report only our code.
set -- --filter "$root/components/loupedeck/" --filter "$root/components/script/" --filter "$root/components/config/" \
    --filter "$root/components/services/" --filter "$root/components/spotify/" --filter "$root/components/render/render_text.c" \
    --exclude "$root/components/.*/test/" --exclude "$root/components/script/script_store.c"
gcovr -r "$root" --object-directory "$work" "$@" \
    --txt "$cov/summary.txt" --txt-metric branch --html-details "$cov/index.html" --json-summary "$cov/summary.json" \
    --print-summary
gcovr -r "$root" --object-directory "$work" "$@" --txt -
gcovr -r "$root" --object-directory "$work" "$@" --txt - --txt-metric branch
# Threshold gate (runs last so the reports above are always produced).
gcovr -r "$root" --object-directory "$work" "$@" --fail-under-line "$LD_COV_MIN_LINE" > /dev/null \
    || { echo "COVERAGE GATE FAILED: total line coverage is below ${LD_COV_MIN_LINE}%" >&2; exit 2; }
echo "coverage gate OK (>= ${LD_COV_MIN_LINE}% lines)"
