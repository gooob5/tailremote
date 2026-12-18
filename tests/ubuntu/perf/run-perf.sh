#!/usr/bin/env bash
# Real performance run on a desktop session (no simulated numbers):
#   startup time, idle CPU/RSS, then a viewer streaming an animated
#   full-screen window for TR_PERF_SECONDS with host CPU/RSS sampled from
#   /proc and client-side WebRTC stats.
#
#   TR_SESSION=gnome|x11|kde tests/ubuntu/perf/run-perf.sh /path/to/tailremote [playwright-dir]
#
# Prints a JSON result line prefixed with "PERF ".
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
BIN="$(readlink -f "${1:?tailremote binary}")"
export TR_APP_EXEC="$BIN"
PWDIR="${2:-$HOME/pw}"
if [[ -z "${CHROME:-}" ]]; then
  for c in /usr/bin/google-chrome /usr/bin/google-chrome-stable /snap/bin/chromium; do
    [[ -x "$c" ]] && { CHROME="$c"; break; }
  done
fi
export CHROME

if [[ -z "${TR_IN_SESSION:-}" ]]; then
  export TR_IN_SESSION=1
  case "${TR_SESSION:-gnome}" in
    gnome) exec "$ROOT/tests/ubuntu/run-in-gnome-headless.sh" -- "$0" "$@" ;;
    x11) exec "$ROOT/tests/ubuntu/run-in-x11.sh" --wm "${TR_X11_WM:-openbox}" -- "$0" "$@" ;;
    kde) exec "$ROOT/tests/ubuntu/kde/run-kde-seat-session.sh" -- "$0" "$@" ;;
    *) echo "TR_SESSION must be gnome, x11 or kde" >&2; exit 2 ;;
  esac
fi

WORK="$(mktemp -d /tmp/tr-perf.XXXXXX)"
TOKEN=perftok
URL=http://127.0.0.1:7443
export HOME_SAVE="$HOME"
mkdir -p "$WORK/home/.config"
if [[ "${TR_SESSION:-gnome}" == kde ]]; then
  gdbus call --session --dest org.freedesktop.impl.portal.PermissionStore \
    --object-path /org/freedesktop/impl/portal/PermissionStore \
    --method org.freedesktop.impl.portal.PermissionStore.SetPermission \
    kde-authorized true remote-desktop tailremote "['yes']" >/dev/null
fi

CLK=$(getconf CLK_TCK)
cpu_ticks() { awk '{print $14+$15}' "/proc/$1/stat"; }
rss_kb() { awk '/^VmRSS/{print $2}' "/proc/$1/status"; }
hwm_kb() { awk '/^VmHWM/{print $2}' "/proc/$1/status"; }

t_start=$(date +%s%N)
# Measure the session's own monitor (the automatic virtual display is off).
mkdir -p "$WORK/home/.config/tailremote"
printf '{"autoVirtualDisplay":%s}\n' "${TR_AUTO_VD:-false}" > "$WORK/home/.config/tailremote/settings.json"
HOME="$WORK/home" XDG_CONFIG_HOME="$WORK/home/.config" \
  "$BIN" up --direct --token "$TOKEN" --no-serve --port 7443 --web-dir "$ROOT/web" >"$WORK/host.log" 2>&1 &
HPID=$!
trap 'kill $HPID 2>/dev/null; kill ${APID:-} 2>/dev/null; true' EXIT
for _ in $(seq 1 200); do
  curl -fs -o /dev/null -H "Cookie: tr_auth=$TOKEN" "$URL/api/status" && break
  sleep 0.025
done
t_ready=$(date +%s%N)
startup_ms=$(( (t_ready - t_start) / 1000000 ))

# Idle (no viewer) for 10 s.
c0=$(cpu_ticks $HPID); sleep 10; c1=$(cpu_ticks $HPID)
idle_cpu=$(awk -v a="$c0" -v b="$c1" -v k="$CLK" 'BEGIN{printf "%.2f", (b-a)/k/10*100}')
idle_rss=$(rss_kb $HPID)

python3 "$HERE/animate.py" >/dev/null 2>&1 &
APID=$!
sleep 2

cp "$HERE/perf_stream.mjs" "$PWDIR/.tr_perf_stream.mjs"
SECS="${TR_PERF_SECONDS:-30}"
(
  if [[ "$CHROME" == /snap/* ]]; then
    cd "$PWDIR" && HOME="$HOME_SAVE" XDG_RUNTIME_DIR="/run/user/$(id -u)" \
      DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$(id -u)/bus" \
      TR_URL="$URL" TR_TOKEN="$TOKEN" TR_PERF_SECONDS="$SECS" TR_PERF_SHOT="${TR_PERF_SHOT:-}" node .tr_perf_stream.mjs
  else
    cd "$PWDIR" && HOME="$HOME_SAVE" TR_URL="$URL" TR_TOKEN="$TOKEN" TR_PERF_SECONDS="$SECS" TR_PERF_SHOT="${TR_PERF_SHOT:-}" node .tr_perf_stream.mjs
  fi
) >"$WORK/client.out" 2>&1 &
CPID=$!
# Sample host CPU over the client's measurement window (it waits for first
# frame + 3 s settle before measuring; start sampling 5 s in).
sleep 5
s0=$(cpu_ticks $HPID); ts0=$(date +%s%N)
peak_rss=0
while kill -0 $CPID 2>/dev/null; do
  r=$(rss_kb $HPID); (( r > peak_rss )) && peak_rss=$r
  sleep 1
done
s1=$(cpu_ticks $HPID); ts1=$(date +%s%N)
stream_cpu=$(awk -v a="$s0" -v b="$s1" -v k="$CLK" -v t0="$ts0" -v t1="$ts1" 'BEGIN{printf "%.1f", (b-a)/k/((t1-t0)/1e9)*100}')
client=$(tail -1 "$WORK/client.out")
enc=$(curl -fs -H "Cookie: tr_auth=$TOKEN" "$URL/api/status" | python3 -c 'import json,sys; d=json.load(sys.stdin); print(d.get("desktopBackend",""))' 2>/dev/null || true)
encoder=$(grep -oE "\[(openh264|vaapi|nvenc)[^]]*\][^\n]*" "$WORK/host.log" | head -1 | tr '"' "'")
hwm=$(hwm_kb $HPID)
echo "PERF {\"session\":\"${TR_SESSION:-gnome}\",\"backend\":\"$enc\",\"cpus\":$(nproc),\"startupMs\":$startup_ms,\"idleCpuPct\":$idle_cpu,\"idleRssKb\":$idle_rss,\"streamCpuPct\":$stream_cpu,\"streamPeakRssKb\":$peak_rss,\"hwmRssKb\":$hwm,\"encoder\":\"$encoder\",\"client\":$client}"
