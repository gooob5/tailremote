#!/usr/bin/env bash
# Full end-to-end run on Ubuntu inside a private headless GNOME session:
#   input oracle (GTK) + `tailremote up --direct` + Chromium viewer (Playwright).
#
#   tests/ubuntu/e2e/run-e2e.sh /path/to/tailremote [playwright-dir]
#
# CHROME: a Chrome/Chromium with H.264 (default: google-chrome, else snap chromium);
# Playwright's bundled Chromium has no proprietary codecs.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
BIN="${1:?tailremote binary}"
PWDIR="${2:-$HOME/pw}"
if [[ -z "${CHROME:-}" ]]; then
  for c in /usr/bin/google-chrome /usr/bin/google-chrome-stable /snap/bin/chromium; do
    [[ -x "$c" ]] && { CHROME="$c"; break; }
  done
fi
export CHROME="${CHROME:?no H.264-capable Chrome/Chromium found; set CHROME}"

if [[ -z "${TR_IN_SESSION:-}" ]]; then
  export TR_IN_SESSION=1
  # TR_SESSION=gnome (default, headless GNOME Shell) or x11 (Xvfb + TR_X11_WM).
  case "${TR_SESSION:-gnome}" in
    gnome) exec "$ROOT/tests/ubuntu/run-in-gnome-headless.sh" -- "$0" "$@" ;;
    x11) export TR_EXPECT_VIRTUAL="${TR_EXPECT_VIRTUAL:-0}"
         exec "$ROOT/tests/ubuntu/run-in-x11.sh" -- "$0" "$@" ;;
    *) echo "TR_SESSION must be gnome or x11" >&2; exit 2 ;;
  esac
fi

WORK="$(mktemp -d /tmp/tr-e2e.XXXXXX)"
export HOME_SAVE="$HOME"
export TR_HOME="$WORK/home"
mkdir -p "$TR_HOME/Downloads" "$TR_HOME/Desktop" "$TR_HOME/.config"
export TR_ORACLE_LOG="$WORK/oracle.jsonl"
export TR_TOKEN="e2etok"
export TR_URL="http://127.0.0.1:7442"
HOSTLOG="$WORK/host.log"

python3 "$HERE/input_oracle.py" "$TR_ORACLE_LOG" >>"$WORK/oracle.out" 2>&1 &
ORACLE_PID=$!
for _ in $(seq 1 50); do grep -q ready "$TR_ORACLE_LOG" 2>/dev/null && break; sleep 0.1; done

start_host() {
  HOME="$TR_HOME" XDG_CONFIG_HOME="$TR_HOME/.config" \
    TAILREMOTE_DEBUG_INPUT=1 "$BIN" up --direct --token "$TR_TOKEN" --no-serve --port 7442 --web-dir "$ROOT/web" >>"$HOSTLOG" 2>&1 &
  echo $! >"$WORK/host.pid"
  for _ in $(seq 1 50); do
    curl -fs -o /dev/null -H "Cookie: tr_auth=$TR_TOKEN" "$TR_URL/api/status" && return 0
    sleep 0.1
  done
  echo "host did not start" >&2; tail -30 "$HOSTLOG" >&2; return 1
}
stop_host() {
  local pid; pid="$(cat "$WORK/host.pid")"
  kill "$pid" 2>/dev/null || true
  for _ in $(seq 1 50); do kill -0 "$pid" 2>/dev/null || return 0; sleep 0.1; done
  kill -9 "$pid" 2>/dev/null || true
}
{
  echo '#!/usr/bin/env bash'
  # Restore the test session environment (the browser runs with the real
  # user bus, and this script inherits the browser's environment).
  for v in DBUS_SESSION_BUS_ADDRESS XDG_RUNTIME_DIR WAYLAND_DISPLAY DISPLAY \
           XDG_CURRENT_DESKTOP XDG_SESSION_TYPE GDK_BACKEND; do
    if [[ -n "${!v:-}" ]]; then printf 'export %s=%q\n' "$v" "${!v}"; else echo "unset $v"; fi
  done
  declare -f start_host stop_host
  echo 'stop_host; start_host'
} >"$WORK/restart.sh"
chmod +x "$WORK/restart.sh"
export BIN ROOT HOSTLOG WORK
export TR_RESTART_CMD="$WORK/restart.sh"
export TR_RESULTS="$WORK/results.json"

start_host
set +e
cp "$HERE/viewer_e2e.mjs" "$PWDIR/.tr_viewer_e2e.mjs"
# The browser runs outside the private session: snap confinement tracks apps
# through the real user systemd/D-Bus, not the test session's private bus.
if [[ "$CHROME" == /snap/* ]]; then
  (cd "$PWDIR" && HOME="$HOME_SAVE" XDG_RUNTIME_DIR="/run/user/$(id -u)" \
     DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$(id -u)/bus" node .tr_viewer_e2e.mjs)
else
  (cd "$PWDIR" && HOME="$HOME_SAVE" node .tr_viewer_e2e.mjs)
fi
rc=$?
set -e
stop_host
kill "$ORACLE_PID" 2>/dev/null || true
echo "--- host log (tail) ---"
tail -25 "$HOSTLOG"
echo "artifacts: $WORK"
exit $rc
