#!/usr/bin/env bash
# Run a command inside a private KDE Plasma (KWin) Wayland session with a
# virtual output, PipeWire and xdg-desktop-portal(-kde). No hardware needed.
#
#   tests/ubuntu/run-in-kde-wayland.sh [--size WxH] [--app-desktop F] -- <command...>
#
# The default virtual backend has no OpenGL, so KWin offers no screencast;
# for capture tests use tests/ubuntu/kde/run-kde-seat-session.sh (DRM + vkms).
set -euo pipefail
SIZE=1280x720
APP_DESKTOP=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --size) SIZE="$2"; shift 2 ;;
    # Make an app's .desktop file visible to the portal and KService (a
    # source-tree run has no installed tailremote.desktop).
    --app-desktop) APP_DESKTOP="$2"; shift 2 ;;
    --) shift; break ;;
    *) break ;;
  esac
done
[[ $# -gt 0 ]] || { echo "usage: $0 [--size WxH] -- cmd..." >&2; exit 2; }

if [[ -z "${TR_INSIDE_DBUS:-}" ]]; then
  RT="$(mktemp -d /tmp/tr-kde-rt.XXXXXX)"
  chmod 700 "$RT"
  export XDG_RUNTIME_DIR="$RT" TR_INSIDE_DBUS=1
  set +e
  dbus-run-session -- "$0" --size "$SIZE" ${APP_DESKTOP:+--app-desktop "$APP_DESKTOP"} -- "$@"
  rc=$?
  set -e
  # xdg-document-portal leaves a FUSE mount in the runtime dir.
  fusermount3 -u "$RT/doc" 2>/dev/null || fusermount -u "$RT/doc" 2>/dev/null || true
  rm -rf "$RT" 2>/dev/null || true
  exit $rc
fi

LOG="${TR_KDE_LOG:-$XDG_RUNTIME_DIR/session.log}"
pids=()
cleanup() {
  for p in "${pids[@]}"; do kill "$p" 2>/dev/null || true; done
  wait 2>/dev/null || true
}
trap cleanup EXIT

export XDG_SESSION_TYPE=wayland XDG_CURRENT_DESKTOP=KDE KDE_FULL_SESSION=true
export WAYLAND_DISPLAY=tr-kde-0 QT_QPA_PLATFORM=wayland
unset DISPLAY
if [[ -n "$APP_DESKTOP" ]]; then
  mkdir -p "$XDG_RUNTIME_DIR/data/applications"
  # GLib ignores an entry whose Exec binary does not exist, so point it at
  # the binary under test (TR_APP_EXEC) when the package is not installed.
  exe="${TR_APP_EXEC:-$(sed -n 's/^Exec=\([^ ]*\).*/\1/p' "$APP_DESKTOP" | head -1)}"
  sed "s|^Exec=[^ ]*|Exec=$exe|" "$APP_DESKTOP" >"$XDG_RUNTIME_DIR/data/applications/$(basename "$APP_DESKTOP")"
  export XDG_DATA_DIRS="$XDG_RUNTIME_DIR/data:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
fi
# KWin grants restricted protocols (zkde_screencast, fake_input) by looking up
# the client's .desktop file through KService; plasma-session normally builds
# that cache. Without plasma-workspace there is no applications.menu, so
# provide a minimal one that includes every installed .desktop file.
if [[ ! -e /etc/xdg/menus/applications.menu && ! -e /etc/xdg/menus/plasma-applications.menu ]]; then
  mkdir -p "$XDG_RUNTIME_DIR/xdg/menus"
  cat >"$XDG_RUNTIME_DIR/xdg/menus/applications.menu" <<'MENU'
<!DOCTYPE Menu PUBLIC "-//freedesktop//DTD Menu 1.0//EN" "http://www.freedesktop.org/standards/menu-spec/1.0/menu.dtd">
<Menu><Name>Applications</Name><DefaultAppDirs/><DefaultDirectoryDirs/><Include><All/></Include></Menu>
MENU
  export XDG_CONFIG_DIRS="$XDG_RUNTIME_DIR/xdg:${XDG_CONFIG_DIRS:-/etc/xdg}"
elif [[ -e /etc/xdg/menus/plasma-applications.menu ]]; then
  export XDG_MENU_PREFIX=plasma-
fi
if command -v kbuildsycoca6 >/dev/null; then kbuildsycoca6 >>"$LOG" 2>&1 || true; fi
dbus-update-activation-environment XDG_SESSION_TYPE XDG_CURRENT_DESKTOP KDE_FULL_SESSION \
  ${XDG_CONFIG_DIRS:+XDG_CONFIG_DIRS} ${XDG_MENU_PREFIX:+XDG_MENU_PREFIX} ${XDG_DATA_DIRS:+XDG_DATA_DIRS} \
  WAYLAND_DISPLAY QT_QPA_PLATFORM XDG_RUNTIME_DIR >>"$LOG" 2>&1 || true

pipewire >>"$LOG" 2>&1 & pids+=($!)
sleep 0.5
wireplumber >>"$LOG" 2>&1 & pids+=($!)
# Ubuntu desktops run pipewire-pulse too (a sink to capture audio from).
if command -v pipewire-pulse >/dev/null; then pipewire-pulse >>"$LOG" 2>&1 & pids+=($!); fi

W="${SIZE%x*}"; H="${SIZE#*x}"
if [[ "${TR_KDE_BACKEND:-virtual}" == drm ]]; then
  # Real DRM/KMS backend on a vkms device (sudo modprobe vkms). Gives KWin
  # OpenGL compositing via Mesa llvmpipe, which its screencast plugin needs.
  # KWin takes DRM master through logind, so this must run inside an active
  # seat0 session: see tests/ubuntu/kde/run-kde-seat-session.sh.
  KWIN_COMPOSE=O2 kwin_wayland --drm --socket "$WAYLAND_DISPLAY" \
    --no-lockscreen --no-global-shortcuts >>"$LOG" 2>&1 & pids+=($!)
else
  kwin_wayland --virtual --width "$W" --height "$H" --socket "$WAYLAND_DISPLAY" \
    --no-lockscreen --no-global-shortcuts >>"$LOG" 2>&1 & pids+=($!)
fi
for _ in $(seq 1 100); do [[ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ]] && break; sleep 0.1; done
[[ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ]] || { echo "kwin_wayland did not start (see $LOG)" >&2; exit 1; }
sleep 1

set +e
"$@"
rc=$?
set -e
exit $rc
