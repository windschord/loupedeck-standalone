#!/bin/sh
# CI guard for REQ-0109/0638: "format storage" must not remove the credentials, which live in NVS (namespace "auth").
# The host tests cannot see this (it is a property of the firmware's storage code), so check the sources instead:
#   1. components/config and the h_storage_format handler (components/webui/webui.c) use no NVS API and never name the
#      "auth" namespace;
#   2. nothing erases the whole NVS (REQ-0037, REQ-0051); raw sectors only components/nvskeep (repair of NVS with a copy of all
#      entries).
set -eu
cd "$(dirname "$0")/.."
bad=0
nvs='nvs_(flash_erase|flash_erase_partition|flash_deinit|erase_all|erase_key|open|set_|flash_init)|esp_partition_erase'

if grep -rEn "$nvs|\"auth\"|nvs\.h" components/config; then
    echo "::error::components/config must not use NVS or the \"auth\" namespace"; bad=1
fi
# the body of h_storage_format: from its definition to the next top-level closing brace
body=$(awk '/^static esp_err_t h_storage_format\(/{p=1} p{print} p&&/^}/{exit}' components/webui/webui.c)
[ -n "$body" ] || { echo "::error::h_storage_format not found (update scripts/check_auth_storage.sh)"; exit 1; }
if printf '%s\n' "$body" | grep -En "$nvs|\"auth\"|esp_partition"; then
    echo "::error::h_storage_format must not touch NVS / the auth namespace"; bad=1
fi
# nothing in the project may erase NVS
if grep -rEn "nvs_flash_erase|nvs_erase_all" --include='*.c' --include='*.h' main components; then
    echo "::error::nothing may erase NVS"; bad=1
fi
if grep -rEn "esp_partition_(erase|write)|esp_flash_(erase|write)" --include='*.c' --include='*.h' main components \
    | grep -Ev '^components/(nvskeep/|[a-z]+/test/)'; then
    echo "::error::raw flash access outside components/nvskeep"; bad=1
fi
[ "$bad" = 0 ] && echo "auth storage check: ok"
exit "$bad"
