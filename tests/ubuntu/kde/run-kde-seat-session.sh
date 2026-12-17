#!/usr/bin/env bash
# Run a command inside a private KDE Plasma (KWin) Wayland session on a real
# logind seat0 session, with a vkms virtual GPU. This is what KWin's
# screencast (and so xdg-desktop-portal-kde RemoteDesktop) needs: OpenGL
# compositing on a DRM device it holds master on.
#
# Test machines only: loads the vkms module, switches the active VT and runs
# a transient PAM "login" unit as the calling user (needs sudo).
#
#   tests/ubuntu/kde/run-kde-seat-session.sh [--vt N] -- <command...>
#
# The command's output goes to stdout; the exit code is the command's.
set -euo pipefail
VT=7
while [[ $# -gt 0 ]]; do
  case "$1" in
    --vt) VT="$2"; shift 2 ;;
    --) shift; break ;;
    *) break ;;
  esac
done
[[ $# -gt 0 ]] || { echo "usage: $0 [--vt N] -- cmd..." >&2; exit 2; }
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"

sudo modprobe vkms
for _ in $(seq 1 30); do [[ -e /dev/dri/card0 ]] && break; sleep 0.1; done
[[ -e /dev/dri/card0 ]] || { echo "vkms: no /dev/dri/card0" >&2; exit 1; }

OUT="$(mktemp -d /tmp/tr-kde-seat.XXXXXX)"
chmod 755 "$OUT"
UNIT="tr-kde-seat-$$"
# Everything the inner command needs from the caller's environment.
{
  echo '#!/usr/bin/env bash'
  for v in PATH CHROME TR_SESSION TR_EXPECT_VIRTUAL TR_EXPECT_BACKEND TR_SHOTS TR_KDE_LOG TR_IN_SESSION TR_KDE_NO_PREAUTH TR_PERF_SHOT TR_PERF_SECONDS TR_APP_EXEC; do
    [[ -n "${!v:-}" ]] && printf 'export %s=%q\n' "$v" "${!v}"
  done
  echo 'for _ in $(seq 1 50); do [ "$(loginctl show-session "$XDG_SESSION_ID" -p Active --value)" = yes ] && break; sleep 0.2; done'
  printf 'cd %q\n' "$PWD"
  printf 'TR_KDE_BACKEND=drm %q --app-desktop %q --' "$ROOT/tests/ubuntu/run-in-kde-wayland.sh" \
    "$ROOT/linux/packaging/tailremote.desktop"
  printf ' %q' "$@"
  printf ' >%q 2>&1\n' "$OUT/out.log"
  printf 'echo $? >%q\n' "$OUT/rc"
} >"$OUT/inner.sh"
chmod 755 "$OUT/inner.sh"

sudo systemctl reset-failed "$UNIT" 2>/dev/null || true
sudo chvt "$VT"
sudo systemd-run --quiet --unit "$UNIT" -p PAMName=login -p User="$(id -un)" \
  -p TTYPath="/dev/tty$VT" -p StandardInput=tty-force -p StandardOutput=journal \
  -p Environment=XDG_SESSION_TYPE=wayland -p Environment=XDG_SESSION_CLASS=user \
  "$OUT/inner.sh"
while [[ ! -e "$OUT/rc" ]]; do
  if ! systemctl is-active --quiet "$UNIT" && [[ ! -e "$OUT/rc" ]]; then
    sleep 1; [[ -e "$OUT/rc" ]] || { echo "session unit ended without a result" >&2; break; }
  fi
  sleep 1
done
cat "$OUT/out.log" 2>/dev/null || true
rc="$(cat "$OUT/rc" 2>/dev/null || echo 1)"
rm -rf "$OUT"
exit "$rc"
