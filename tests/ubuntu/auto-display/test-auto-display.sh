#!/usr/bin/env bash
# Automatic virtual display on GNOME: real monitors off while the virtual
# display exists, and the exact previous layout back afterwards.
#
#   TR_GNOME_EXTRA_MONITOR=800x600 tests/ubuntu/run-in-gnome-headless.sh -- \
#     tests/ubuntu/auto-display/test-auto-display.sh <tailremote binary>
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
BIN="$(readlink -f "$1")"
LAYOUT="python3 $HERE/mutter_layout.py"
WORK="$(mktemp -d)"
HOME_SAVE="$HOME"
export HOME="$WORK/home" XDG_CONFIG_HOME="$WORK/home/.config" XDG_STATE_HOME="$WORK/home/.local/state"
mkdir -p "$XDG_CONFIG_HOME"
TOKEN=autovdtok
URL=http://127.0.0.1:7442
pass=0; fail=0
ok()  { echo "ok - $*"; pass=$((pass+1)); }
bad() { echo "FAIL - $*"; fail=$((fail+1)); }
check() { local name="$1"; shift; if "$@"; then ok "$name"; else bad "$name"; fi; }
api() { curl -fsS -H "Cookie: tr_auth=$TOKEN" -H 'Content-Type: application/json' "$@"; }
HOST_PID=""
start_host() {
  "$BIN" up --direct --token "$TOKEN" --no-serve --port 7442 --web-dir "$ROOT/web" >>"$WORK/host.log" 2>&1 &
  HOST_PID=$!
  for _ in $(seq 1 50); do api -o /dev/null "$URL/api/status" 2>/dev/null && return 0; sleep 0.2; done
  return 1
}
stop_host() { [[ -n "$HOST_PID" ]] && kill "$HOST_PID" 2>/dev/null; wait "$HOST_PID" 2>/dev/null; HOST_PID=""; }
trap 'stop_host; rm -rf "$WORK"' EXIT
settle() { sleep "${1:-1.5}"; }
# Same layout: positions, scale, rotation, connectors and modes, and primary
# when the original names exactly one (Mutter's headless backend reports every
# logical monitor as primary; ApplyMonitorsConfig accepts only one).
same_layout() {
  python3 - "$1" "$2" <<'PY'
import json, sys
a, b = json.loads(sys.argv[1]), json.loads(sys.argv[2])
one_primary = sum(l["primary"] for l in a["logical"]) == 1
def norm(x):
    out = []
    for l in x["logical"]:
        l = dict(l)
        if not one_primary:
            l.pop("primary")
        out.append(l)
    return out, x.get("layout-mode")
if norm(a) != norm(b):
    print("# layouts differ:\n#  want %s\n#  got  %s" % (norm(a), norm(b)))
    sys.exit(1)
PY
}
logical_count() { $LAYOUT get | python3 -c 'import json,sys; print(len(json.load(sys.stdin)["logical"]))'; }

# A layout Mutter would not pick by itself: offset, primary on the second,
# second rotated where supported.
$LAYOUT set-test-layout >"$WORK/transform" || { echo "could not set a test layout"; exit 1; }
settle
ORIG="$($LAYOUT get)"
echo "# original: $ORIG"
check "test layout has two monitors" test "$(logical_count)" = 2

start_host || { echo "host did not start"; cat "$WORK/host.log"; exit 1; }
# Opt-in: a fresh install leaves the real monitors alone.
check "default is off" bash -c "curl -fsS -H 'Cookie: tr_auth=$TOKEN' $URL/api/status | grep -q '\"autoVirtualDisplay\":false'"
api -o /dev/null -X POST "$URL/api/displays" -d '{"width":1470,"height":956,"hiDPI":true,"refreshHz":60}'
settle
check "default off: real monitors stay on" test "$(logical_count)" = 3
api -o /dev/null -X DELETE "$URL/api/displays/TAILREMOTE"
settle 2
check "default off: layout unchanged" same_layout "$ORIG" "$($LAYOUT get)"
stop_host
HOME="$HOME" "$BIN" set auto-virtual-display on >/dev/null
start_host || { echo "host restart"; exit 1; }
check "status reports autoVirtualDisplay" bash -c "curl -fsS -H 'Cookie: tr_auth=$TOKEN' $URL/api/status | grep -q '\"autoVirtualDisplay\":true'"

# 1. Create (as the viewer does on connect): the virtual display is the only output.
api -o "$WORK/created.json" -X POST "$URL/api/displays" -d '{"width":1470,"height":956,"hiDPI":true,"refreshHz":60}'
settle
SOLO="$($LAYOUT get)"
echo "# solo: $SOLO"
check "one logical monitor while connected" test "$(logical_count)" = 1
check "it is primary at scale 2" python3 -c "
import json,sys; l=json.loads(sys.argv[1])['logical'][0]; sys.exit(0 if l['primary'] and l['scale']==2.0 else 1)" "$SOLO"
check "real monitors are off" python3 -c "
import json,sys; o=json.loads(sys.argv[1]); s=json.loads(sys.argv[2])
real={m[0] for l in o['logical'] for m in l['monitors']}
on={m[0] for l in s['logical'] for m in l['monitors']}
sys.exit(0 if not (real & on) else 1)" "$ORIG" "$SOLO"
check "status lists only the virtual display" bash -c "curl -fsS -H 'Cookie: tr_auth=$TOKEN' $URL/api/status | python3 -c 'import json,sys; d=json.load(sys.stdin)[\"displays\"]; sys.exit(0 if len(d)==1 and d[0][\"isVirtual\"] else 1)'"
check "layout saved to the state file (0600)" bash -c "test \"\$(stat -c %a '$XDG_STATE_HOME/tailremote/display-layout')\" = 600"

# 2. Resize (viewer window or device change): still the only output.
api -o /dev/null -X POST "$URL/api/displays/TAILREMOTE/mode" -d '{"width":1280,"height":800,"hiDPI":false,"refreshHz":60}'
settle 2
check "still one logical monitor after resize" test "$(logical_count)" = 1

# 3. Remove: exact original layout back.
api -o /dev/null -X DELETE "$URL/api/displays/TAILREMOTE"
settle 2
AFTER="$($LAYOUT get)"
echo "# after: $AFTER"
check "exact layout restored after remove" same_layout "$ORIG" "$AFTER"
check "state file removed" test ! -e "$XDG_STATE_HOME/tailremote/display-layout"

# 4. Host killed while the real monitors are off: next start restores.
api -o /dev/null -X POST "$URL/api/displays" -d '{"width":1470,"height":956,"hiDPI":true,"refreshHz":60}'
settle
check "solo again" test "$(logical_count)" = 1
kill -9 "$HOST_PID"; wait "$HOST_PID" 2>/dev/null; HOST_PID=""
settle 2
echo "# after kill (Mutter's choice): $($LAYOUT get)"
start_host || bad "host restart"
settle 2
check "exact layout restored on next host start" same_layout "$ORIG" "$($LAYOUT get)"
check "state file removed after recovery" test ! -e "$XDG_STATE_HOME/tailremote/display-layout"

# 5. Setting off: real monitors stay on.
stop_host
HOME="$HOME" "$BIN" set auto-virtual-display off >/dev/null
start_host || bad "host restart"
check "status reports autoVirtualDisplay off" bash -c "curl -fsS -H 'Cookie: tr_auth=$TOKEN' $URL/api/status | grep -q '\"autoVirtualDisplay\":false'"
api -o /dev/null -X POST "$URL/api/displays" -d '{"width":1470,"height":956,"hiDPI":true,"refreshHz":60}'
settle
check "real monitors stay on with the setting off" test "$(logical_count)" = 3
api -o /dev/null -X DELETE "$URL/api/displays/TAILREMOTE"
settle 2
check "layout unchanged with the setting off" same_layout "$ORIG" "$($LAYOUT get)"

# 6. The real viewer (Chromium + Playwright, when available) does it on connect.
PWDIR="${TR_PW_DIR:-$HOME_SAVE/pw}"
run_viewer() { # <script.mjs> <label>
  local script="$1" label="$2"
  stop_host
  HOME="$HOME" "$BIN" set auto-virtual-display on >/dev/null
  start_host || bad "host restart"
  cp "$HERE/$script" "$PWDIR/.tr_$script"
  # Snap Chromium runs against the real user bus (see e2e/run-e2e.sh); the
  # layout command needs the test session's bus.
  local snapenv=()
  [[ "$CHROME" == /snap/* ]] && snapenv=(XDG_RUNTIME_DIR="/run/user/$(id -u)")
  if (cd "$PWDIR" && env HOME="$HOME_SAVE" TR_URL="$URL" TR_TOKEN="$TOKEN" CHROME="$CHROME" \
        TR_LAYOUT_CMD="env DBUS_SESSION_BUS_ADDRESS=$DBUS_SESSION_BUS_ADDRESS $LAYOUT get" \
        "${snapenv[@]}" ${snapenv:+DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$(id -u)/bus"} \
        node ".tr_$script") >"$WORK/$script.out" 2>&1; then
    ok "$label: $(grep -c '^ok' "$WORK/$script.out") checks"
  else
    bad "$label"
  fi
  sed 's/^/#   /' "$WORK/$script.out"
  rm -f "$PWDIR/.tr_$script"
}
if [[ -n "${CHROME:-}" && -d "$PWDIR/node_modules/playwright" ]]; then
  run_viewer viewer_auto_display.mjs "viewer"
  # 7. Two viewers of different sizes, then a resize while both stream.
  run_viewer viewer_shared_display.mjs "shared display"
else
  echo "# viewer checks skipped (set CHROME and TR_PW_DIR with Playwright)"
fi

echo "auto display: $pass passed, $fail failed"
[[ $fail -eq 0 ]]
