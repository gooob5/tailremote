#!/usr/bin/env bash
# Run a command inside a private X11 session: Xvfb (RandR, MIT-SHM, XTEST,
# DAMAGE) + private D-Bus + PipeWire, optionally under a window manager.
#
#   tests/ubuntu/run-in-x11.sh [--size WxH] [--wm kwin_x11|gnome-shell|xfwm4|openbox|none] -- <command...>
#
# Exports DISPLAY, XDG_SESSION_TYPE=x11 and no WAYLAND_DISPLAY, so TailRemote
# selects its X11 backend (no Mutter on the bus).
set -euo pipefail
SIZE=1280x720
WM="${TR_X11_WM:-none}"
while [[ $# -gt 0 ]]; do
  case "$1" in
    --size) SIZE="$2"; shift 2 ;;
    --wm) WM="$2"; shift 2 ;;
    --) shift; break ;;
    *) break ;;
  esac
done
[[ $# -gt 0 ]] || { echo "usage: $0 [--size WxH] [--wm WM] -- cmd..." >&2; exit 2; }

if [[ -z "${TR_INSIDE_DBUS:-}" ]]; then
  RT="$(mktemp -d /tmp/tr-x11-rt.XXXXXX)"
  chmod 700 "$RT"
  export XDG_RUNTIME_DIR="$RT" TR_INSIDE_DBUS=1
  set +e
  dbus-run-session -- "$0" --size "$SIZE" --wm "$WM" -- "$@"
  rc=$?
  set -e
  # xdg-document-portal may leave a FUSE mount in the runtime dir.
  fusermount3 -u "$RT/doc" 2>/dev/null || fusermount -u "$RT/doc" 2>/dev/null || true
  rm -rf "$RT" 2>/dev/null || true
  exit $rc
fi

LOG="${TR_X11_LOG:-$XDG_RUNTIME_DIR/session.log}"
pids=()
cleanup() {
  for p in "${pids[@]}"; do kill "$p" 2>/dev/null || true; done
  wait 2>/dev/null || true
}
trap cleanup EXIT

# Pick a free display number.
for n in $(seq 90 120); do
  [[ -e /tmp/.X11-unix/X$n || -e /tmp/.X$n-lock ]] || { DNUM=$n; break; }
done
export DISPLAY=":$DNUM"
Xvfb "$DISPLAY" -screen 0 "${SIZE}x24" +extension RANDR +extension DAMAGE \
  +extension XFIXES -nolisten tcp -noreset >>"$LOG" 2>&1 & pids+=($!)
for _ in $(seq 1 100); do xdpyinfo >/dev/null 2>&1 && break; sleep 0.1; done
xdpyinfo >/dev/null 2>&1 || { echo "Xvfb did not start" >&2; exit 1; }

unset WAYLAND_DISPLAY
export XDG_SESSION_TYPE=x11
export GDK_BACKEND=x11
export QT_QPA_PLATFORM=xcb

case "$WM" in
  kwin_x11) export XDG_CURRENT_DESKTOP=KDE ;;
  gnome-shell) export XDG_CURRENT_DESKTOP=GNOME ;;
  xfwm4) export XDG_CURRENT_DESKTOP=XFCE ;;
  *) export XDG_CURRENT_DESKTOP=X-Generic ;;
esac
# Bus-activated helpers (kglobalaccel, portals) need the X display too.
dbus-update-activation-environment DISPLAY XDG_SESSION_TYPE XDG_CURRENT_DESKTOP QT_QPA_PLATFORM \
  >>"$LOG" 2>&1 || true
case "$WM" in
  kwin_x11) kwin_x11 --replace >>"$LOG" 2>&1 & pids+=($!) ;;
  # GNOME on Xorg (Ubuntu 24.04 "Ubuntu on Xorg"; GNOME 50 has no X11 session).
  gnome-shell) gnome-shell --x11 --replace >>"$LOG" 2>&1 & pids+=($!) ;;
  xfwm4) xfwm4 >>"$LOG" 2>&1 & pids+=($!) ;;
  openbox) openbox >>"$LOG" 2>&1 & pids+=($!) ;;
  none) ;;
  *) echo "unknown wm $WM" >&2; exit 2 ;;
esac
if [[ "$WM" != none ]]; then
  # Wait until the WM has taken over the screen (EWMH check window).
  for _ in $(seq 1 100); do
    xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null | grep -q "window id" && break
    sleep 0.1
  done
  if ! xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null | grep -q "window id"; then
    echo "run-in-x11: window manager $WM did not start (see $LOG)" >&2
    exit 1
  fi
fi

if command -v pipewire >/dev/null; then
  pipewire >>"$LOG" 2>&1 & pids+=($!)
  sleep 0.5
  wireplumber >>"$LOG" 2>&1 & pids+=($!)
  # Ubuntu desktops run pipewire-pulse too (a sink to capture audio from).
  if command -v pipewire-pulse >/dev/null; then pipewire-pulse >>"$LOG" 2>&1 & pids+=($!); fi
fi

set +e
"$@"
rc=$?
set -e
exit $rc
