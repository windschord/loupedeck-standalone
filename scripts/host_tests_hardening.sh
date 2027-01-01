#!/bin/sh
# Host tests for the SD card storage, the crash records, config validation / name rules / JSON depth guard, the values that arrive by MQTT, the web UI request guards
# (CSRF, bounded body reader), the auth component (password/session/token/backoff/reset logic), the service registry core (schema
# validation, dial state machine, OAuth PKCE helpers), the Spotify core (URI normalisation, JSON parsing) and the settings backup
# (base64, credential envelope, AES-GCM known answers), the check for an older firmware, and the partition table (flashing must not lose settings). Usage: host_tests_hardening.sh [outdir]; env: SANITIZE=1 (ASan+UBSan), COVERAGE=1.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$(mktemp -d)}
"$root/components/storage/test/run_host_test.sh" "$out/storage"
"$root/components/crashlog/test/run_host_test.sh" "$out/crashlog"
"$root/components/config/test/run_host_test.sh" "$out/config"
"$root/components/actions/test/run_host_test.sh" "$out/actions"
"$root/components/webui/test/run_host_test.sh" "$out/webui"
"$root/components/auth/test/run_host_test.sh" "$out/auth"
"$root/components/services/test/run_host_test.sh" "$out/services"
"$root/components/spotify/test/run_host_test.sh" "$out/spotify"
"$root/components/render/test/run_host_test.sh" "$out/render"
"$root/components/backup/test/run_host_test.sh" "$out/backup"
"$root/components/ipscreen/test/run_host_test.sh" "$out/ipscreen"
"$root/components/upgrade/test/run_host_test.sh" "$out/upgrade"
"$root/scripts/check_flash_layout.py"
