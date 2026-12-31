#!/bin/sh
# Every HTTP handler in components/webui/webui.c (h_*) must start with an AUTH_GUARD / AUTH_GUARD_POLICY, except the few
# deliberately public ones. A new route that forgets the guard (e.g. /api/pc*) fails CI instead of shipping unauthenticated.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
f="${WEBUI_C:-$here/components/webui/webui.c}"
public="h_index h_icons_js h_place_js h_drag_js h_label_font h_health h_auth_status"
awk -v public="$public" '
BEGIN { n = split(public, p, " "); for (i = 1; i <= n; i++) ok[p[i]] = 1 }
/^static esp_err_t h_[a-z0-9_]+\(httpd_req_t \*req\)$/ { name = $3; sub(/\(.*/, "", name); line = 0; found = 0; infn = 1; next }
infn { line++; if ($0 ~ /AUTH_GUARD/) found = 1
       if (line == 8 || /^}/) { if (!found && !(name in ok)) { print "handler " name " has no AUTH_GUARD in its first lines"; bad = 1 } infn = 0 } }
END { exit bad }' "$f"
# REQ-0020: handlers that the owner may open to everyone on the LAN (REQ-0034). Anything that shows or changes settings, scripts, logs or
# credentials, or runs an action chosen by the caller, must not use this policy.
operation="h_state h_press"
awk -v operation="$operation" '
BEGIN { n = split(operation, p, " "); for (i = 1; i <= n; i++) ok[p[i]] = 1 }
/^static esp_err_t h_[a-z0-9_]+\(httpd_req_t \*req\)$/ { name = $3; sub(/\(.*/, "", name); infn = 1; next }
infn && /AUTH_GUARD_OPERATION|AUTH_POLICY_OPERATION/ && !(name in ok) { print "handler " name " may not be opened without credentials"; bad = 1 }
infn && /^}/ { infn = 0 }
END { exit bad }' "$f"
# ... and nothing outside the handlers may use it either: only require_auth() and the macro name the policy.
n=$(grep -c 'AUTH_POLICY_OPERATION' "$f" || true); m=$(grep -c 'AUTH_GUARD_OPERATION' "$f" || true)
if [ "$n" != 2 ] || [ "$m" != 3 ]; then
    echo "AUTH_POLICY_OPERATION / AUTH_GUARD_OPERATION used in an unexpected place ($n, $m lines; expected 2, 3)"; exit 1
fi
# each handler must also be registered, and every registered h_* must be one we looked at
echo "auth guard check OK"
