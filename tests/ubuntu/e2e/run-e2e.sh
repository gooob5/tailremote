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
BIN="$(readlink -f "${1:?tailremote binary}")"
export TR_APP_EXEC="$BIN"
PWDIR="${2:-$HOME/pw}"
if [[ -z "${CHROME:-}" ]]; then
  for c in /usr/bin/google-chrome /usr/bin/google-chrome-stable /snap/bin/chromium; do
    [[ -x "$c" ]] && { CHROME="$c"; break; }
  done
fi
export CHROME="${CHROME:?no H.264-capable Chrome/Chromium found; set CHROME}"

if [[ -z "${TR_IN_SESSION:-}" ]]; then
  export TR_IN_SESSION=1
  # TR_SESSION=gnome (default, headless GNOME Shell), x11 (Xvfb + TR_X11_WM)
  # or kde (KDE Plasma Wayland, needs sudo for vkms + a seat session).
  case "${TR_SESSION:-gnome}" in
    gnome) exec "$ROOT/tests/ubuntu/run-in-gnome-headless.sh" -- "$0" "$@" ;;
    x11) export TR_EXPECT_VIRTUAL="${TR_EXPECT_VIRTUAL:-0}"
         exec "$ROOT/tests/ubuntu/run-in-x11.sh" -- "$0" "$@" ;;
    # KDE Plasma Wayland via xdg-desktop-portal (KWin on vkms in a seat session).
    kde) export TR_EXPECT_VIRTUAL="${TR_EXPECT_VIRTUAL:-0}" TR_EXPECT_BACKEND="${TR_EXPECT_BACKEND:-portal}"
         exec "$ROOT/tests/ubuntu/kde/run-kde-seat-session.sh" -- "$0" "$@" ;;
    *) echo "TR_SESSION must be gnome, x11 or kde" >&2; exit 2 ;;
  esac
fi

WORK="$(mktemp -d /tmp/tr-e2e.XXXXXX)"
export HOME_SAVE="$HOME"
export TR_HOME="$WORK/home"
mkdir -p "$TR_HOME/Desktop" "$TR_HOME/.config"
# Localized download folder via xdg-user-dirs, as on a French install.
export TR_DOWNLOAD_DIR="$TR_HOME/Téléchargements"
printf 'XDG_DESKTOP_DIR="$HOME/Desktop"\nXDG_DOWNLOAD_DIR="$HOME/Téléchargements"\n' >"$TR_HOME/.config/user-dirs.dirs"
export TR_ORACLE_LOG="$WORK/oracle.jsonl"
export TR_TOKEN="e2etok"
export TR_URL="http://127.0.0.1:7442"
HOSTLOG="$WORK/host.log"
export TR_HOSTLOG="$HOSTLOG"

if [[ "${TR_SESSION:-gnome}" == kde && -z "${TR_KDE_NO_PREAUTH:-}" ]]; then
  # Pre-authorize remote desktop for app id "tailremote" the way KRdp
  # documents it (flatpak permission-set kde-authorized remote-desktop ...),
  # so no consent dialog is needed in this unattended session.
  gdbus call --session --dest org.freedesktop.impl.portal.PermissionStore \
    --object-path /org/freedesktop/impl/portal/PermissionStore \
    --method org.freedesktop.impl.portal.PermissionStore.SetPermission \
    kde-authorized true remote-desktop tailremote "['yes']" >/dev/null
fi

python3 "$HERE/input_oracle.py" "$TR_ORACLE_LOG" >>"$WORK/oracle.out" 2>&1 &
ORACLE_PID=$!
for _ in $(seq 1 50); do grep -q ready "$TR_ORACLE_LOG" 2>/dev/null && break; sleep 0.1; done

# A stand-in for Steam: records how it was started (game streaming checks).
mkdir -p "$WORK/fakebin"
cat >"$WORK/fakebin/steam" <<FAKE
#!/bin/sh
echo "\$*" >>"$WORK/steam.log"
FAKE
chmod +x "$WORK/fakebin/steam"
export TR_STEAM_LOG="$WORK/steam.log"
export TR_STEAM_SET_CMD="env HOME=$TR_HOME XDG_CONFIG_HOME=$TR_HOME/.config $BIN set steam-on-connect"

start_host() {
  # The checks below drive windows on the session's own monitor; the
  # automatic virtual display (opt-in) is tested by its own suite.
  mkdir -p "$TR_HOME/.config/tailremote"
  [[ -f "$TR_HOME/.config/tailremote/settings.json" ]] || \
    printf '{"autoVirtualDisplay":%s}\n' "${TR_AUTO_VD:-false}" > "$TR_HOME/.config/tailremote/settings.json"
  HOME="$TR_HOME" XDG_CONFIG_HOME="$TR_HOME/.config" PATH="$WORK/fakebin:$PATH" TAILREMOTE_STEAM_LAUNCH_GAP_MS=1000 \
    TAILREMOTE_STREAM_LOG_MS=3000 TAILREMOTE_DEBUG_INPUT=1 "$BIN" up --direct --token "$TR_TOKEN" --no-serve --port 7442 --web-dir "$ROOT/web" >>"$HOSTLOG" 2>&1 &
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
# Restore the test session environment (the browser runs with the real
# user bus, and scripts it runs inherit the browser's environment).
for v in DBUS_SESSION_BUS_ADDRESS XDG_RUNTIME_DIR WAYLAND_DISPLAY DISPLAY \
         XDG_CURRENT_DESKTOP XDG_SESSION_TYPE GDK_BACKEND XDG_DATA_DIRS; do
  if [[ -n "${!v:-}" ]]; then printf 'export %s=%q\n' "$v" "${!v}"; else echo "unset $v"; fi
done >"$WORK/session-env.sh"
{
  echo '#!/usr/bin/env bash'
  printf 'source %q\n' "$WORK/session-env.sh"
  declare -f start_host stop_host
  echo 'stop_host; start_host'
} >"$WORK/restart.sh"
chmod +x "$WORK/restart.sh"
# Puts stdin on the host desktop clipboard from inside the test session.
{
  echo '#!/usr/bin/env bash'
  printf 'source %q\n' "$WORK/session-env.sh"
  if [[ "${TR_SESSION:-gnome}" == kde ]]; then
    echo 'exec wl-copy "$@" >/dev/null 2>&1'
  else
    printf 'exec %q copy "$@"\n' "$BIN"
  fi
} >"$WORK/hostcopy.sh"
chmod +x "$WORK/hostcopy.sh"
export TR_HOST_COPY_CMD="$WORK/hostcopy.sh"
# Plays a WAV file on the host desktop's default PipeWire sink.
{
  echo '#!/usr/bin/env bash'
  printf 'source %q\n' "$WORK/session-env.sh"
  echo 'exec pw-play "$@"'
} >"$WORK/hostplay.sh"
chmod +x "$WORK/hostplay.sh"
export TR_HOST_PLAY_CMD="$WORK/hostplay.sh"
export BIN ROOT HOSTLOG WORK
export TR_RESTART_CMD="$WORK/restart.sh"
export TR_RESULTS="$WORK/results.json"

# Gamepad checks need a writable /dev/uinput (on desktops Steam's udev rule
# grants it). TR_GRANT_UINPUT=1 (CI, test VMs) grants it to this user for the
# run with an ACL; reading the created evdev node needs sudo as well.
if [[ "${TR_GRANT_UINPUT:-}" == 1 ]] && sudo -n true 2>/dev/null; then
  sudo -n modprobe uinput 2>/dev/null || true
  sudo -n setfacl -m "u:$(id -un):rw" /dev/uinput 2>/dev/null ||
    echo "# could not grant /dev/uinput (setfacl from package acl): gamepad checks skipped"
  export TR_EVDEV_READ_CMD="sudo -n python3 $HERE/evdev_read.py"
  # Steam Deck passthrough: /dev/uhid, and a hidraw client playing Steam.
  # The real setup command: vhci-hcd (a virtual USB Steam Deck) and /dev/uhid.
  # The virtual USB device needs the kernel's USB HID driver to make a hidraw node (CI kernels
  # may not ship it); without it the uhid fallback is what gets tested.
  if sudo -n "$BIN" setup-controller --user "$(id -un)" >/dev/null 2>&1 && sudo -n modprobe usbhid 2>/dev/null \
     && { sudo -n modprobe hid-generic 2>/dev/null; sudo -n modprobe hid-steam 2>/dev/null; true; } \
     &&
     [[ -d /sys/bus/usb/drivers/usbhid ]]; then
    export TR_EXPECT_USB_DECK=1
  else
    export TAILREMOTE_DECK_BACKEND=uhid
    echo "# no vhci-hcd or usbhid on this kernel: the uhid fallback is tested instead"
  fi
  sudo -n modprobe uhid 2>/dev/null || true
  sudo -n setfacl -m "u:$(id -un):rw" /dev/uhid 2>/dev/null || true
  export TR_HIDRAW_PROBE_CMD="sudo -n python3 $HERE/hidraw_deck_probe.py"
fi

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
