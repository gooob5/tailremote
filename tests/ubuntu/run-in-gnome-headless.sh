#!/usr/bin/env bash
# Run a command inside a private, headless GNOME Shell (Mutter) Wayland session.
# Used by Ubuntu integration tests: no display hardware or login session needed.
#
#   tests/ubuntu/run-in-gnome-headless.sh [--size WxH] -- <command...>
#
# Starts: private D-Bus session bus, PipeWire + WirePlumber, gnome-shell --headless
# with one virtual monitor. Exports WAYLAND_DISPLAY / XDG_RUNTIME_DIR /
# XDG_CURRENT_DESKTOP for the command, then tears everything down.
set -euo pipefail

SIZE=1280x720
while [[ $# -gt 0 ]]; do
  case "$1" in
    --size) SIZE="$2"; shift 2 ;;
    --) shift; break ;;
    *) break ;;
  esac
done
[[ $# -gt 0 ]] || { echo "usage: $0 [--size WxH] -- cmd..." >&2; exit 2; }

if [[ -z "${TR_INSIDE_DBUS:-}" ]]; then
  RT="$(mktemp -d /tmp/tr-gnome-rt.XXXXXX)"
  chmod 700 "$RT"
  export XDG_RUNTIME_DIR="$RT"
  export TR_INSIDE_DBUS=1
  set +e
  dbus-run-session -- "$0" --size "$SIZE" -- "$@"
  rc=$?
  set -e
  # xdg-document-portal may leave a FUSE mount in the runtime dir.
  fusermount3 -u "$RT/doc" 2>/dev/null || fusermount -u "$RT/doc" 2>/dev/null || true
  rm -rf "$RT" 2>/dev/null || true
  exit $rc
fi

LOG="${TR_GNOME_LOG:-$XDG_RUNTIME_DIR/session.log}"
pids=()
cleanup() {
  for p in "${pids[@]}"; do kill "$p" 2>/dev/null || true; done
  wait 2>/dev/null || true
}
trap cleanup EXIT

pipewire >>"$LOG" 2>&1 & pids+=($!)
sleep 0.5
wireplumber >>"$LOG" 2>&1 & pids+=($!)
pipewire-pulse >>"$LOG" 2>&1 & pids+=($!)

export XDG_SESSION_TYPE=wayland
export XDG_CURRENT_DESKTOP=GNOME
export WAYLAND_DISPLAY=tr-wayland-0
extra=()
# TR_GNOME_EXTRA_MONITOR=WxH: a second monitor (multi-monitor layout tests).
[[ -n "${TR_GNOME_EXTRA_MONITOR:-}" ]] && extra+=(--virtual-monitor "$TR_GNOME_EXTRA_MONITOR")
# TR_GNOME_DEBUG=1: expose org.gnome.Shell.DebugControl for diagnostics.
[[ -n "${TR_GNOME_DEBUG:-}" ]] && extra+=(--debug-control)
gnome-shell --headless --wayland --no-x11 --wayland-display "$WAYLAND_DISPLAY" \
  --virtual-monitor "$SIZE" "${extra[@]}" >>"$LOG" 2>&1 & pids+=($!)

for _ in $(seq 1 100); do
  if gdbus call --session --dest org.gnome.Mutter.RemoteDesktop \
       --object-path /org/gnome/Mutter/RemoteDesktop \
       --method org.freedesktop.DBus.Properties.Get \
       org.gnome.Mutter.RemoteDesktop Version >/dev/null 2>&1 \
     && [[ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ]]; then
    break
  fi
  sleep 0.1
done
if ! [[ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ]]; then
  echo "gnome-shell failed to start; log:" >&2
  tail -40 "$LOG" >&2
  exit 1
fi

# GNOME opens the Activities overview at session start; it would swallow the
# first clicks/keys meant for application windows. Close it and wait until it
# stays closed (GNOME 50 re-opens it when the startup animation completes).
ov_get() {
  gdbus call --session --dest org.gnome.Shell --object-path /org/gnome/Shell \
    --method org.freedesktop.DBus.Properties.Get org.gnome.Shell OverviewActive 2>/dev/null
}
ov_close() {
  gdbus call --session --dest org.gnome.Shell --object-path /org/gnome/Shell \
    --method org.freedesktop.DBus.Properties.Set org.gnome.Shell OverviewActive "<false>" \
    >/dev/null 2>&1
}
closed_streak=0
for _ in $(seq 1 100); do
  if [[ "$(ov_get)" == "(<false>,)" ]]; then
    closed_streak=$((closed_streak + 1))
    [[ $closed_streak -ge 5 ]] && break
  else
    closed_streak=0
    ov_close
  fi
  sleep 0.2
done
if [[ $closed_streak -lt 5 ]]; then
  echo "run-in-gnome-headless: warning: Activities overview did not stay closed" >&2
fi

set +e
"$@"
rc=$?
set -e
exit $rc
