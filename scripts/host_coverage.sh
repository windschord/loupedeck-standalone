#!/bin/sh
# Build and run all host tests with --coverage and produce gcovr reports in $1 (default: coverage/).
# Requires: gcc, python3, gcovr (pip install gcovr).
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
cov=${1:-$root/coverage}
work=$(mktemp -d)
rm -rf "$cov"; mkdir -p "$cov"
COVERAGE=1 "$root/components/loupedeck/test/run_host_test.sh" "$work/proto"
COVERAGE=1 ASAN=0 "$root/components/script/test/run_host_test.sh" "$work/script"
# Berry upstream sources are copied under $work/script/src and are not instrumented; report only our code.
gcovr -r "$root" --object-directory "$work" \
    --filter "$root/components/loupedeck/" --filter "$root/components/script/" \
    --exclude "$root/components/.*/test/" \
    --txt "$cov/summary.txt" --txt-metric branch --html-details "$cov/index.html" --json-summary "$cov/summary.json" \
    --print-summary
gcovr -r "$root" --object-directory "$work" \
    --filter "$root/components/loupedeck/" --filter "$root/components/script/" \
    --exclude "$root/components/.*/test/" --txt - 
gcovr -r "$root" --object-directory "$work" \
    --filter "$root/components/loupedeck/" --filter "$root/components/script/" \
    --exclude "$root/components/.*/test/" --txt - --txt-metric branch
rm -rf "$work"
