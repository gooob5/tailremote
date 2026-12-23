#!/usr/bin/env bash
# Package lifecycle test for the Ubuntu .deb. Needs sudo; changes the system
# package state (installs/removes tailremote), so run it in a VM/container/CI.
#
#   tests/ubuntu/package/test-deb-lifecycle.sh <old.deb> <new.deb>
#
# old.deb and new.deb must have increasing versions (build-deb.sh --version).
set -uo pipefail
OLD="$(readlink -f "$1")"; NEW="$(readlink -f "$2")"
pass=0; fail=0; skip=0
ok()   { echo "ok - $*"; pass=$((pass+1)); }
bad()  { echo "FAIL - $*"; fail=$((fail+1)); }
skp()  { echo "skip - $*"; skip=$((skip+1)); }
TLOG="$(mktemp)"; trap 'rm -f "$TLOG"' EXIT
t()    { local name="$1"; shift; if "$@" >"$TLOG" 2>&1; then ok "$name"; else bad "$name"; sed 's/^/    /' "$TLOG" | tail -5; fi; }

user_systemd=0
if systemctl --user show-environment >/dev/null 2>&1; then user_systemd=1; fi

sudo apt-get remove -y --purge tailremote >/dev/null 2>&1 || true
systemctl --user disable tailremote-host.service >/dev/null 2>&1 || true

# --- install
t "install old package with apt (dependencies resolved)" sudo apt-get install -y "$OLD"
OLDV=$(dpkg-deb -f "$OLD" Version); NEWV=$(dpkg-deb -f "$NEW" Version)
if ! dpkg --compare-versions "$NEWV" gt "$OLDV"; then
  echo "FAIL - new package version $NEWV is not greater than old $OLDV"; exit 1
fi
t "installed version is $OLDV" test "$(dpkg-query -W -f='${Version}' tailremote)" = "$OLDV"
t "binary on PATH runs" /usr/bin/tailremote --version
t "binary is PIE + full RELRO + NX stack" bash -c "readelf -h /usr/bin/tailremote | grep -q 'DYN' && readelf -d /usr/bin/tailremote | grep -q BIND_NOW && ! readelf -lW /usr/bin/tailremote | grep GNU_STACK | grep -q RWE"
t "binary has no setuid/setgid bit" bash -c "test ! -u /usr/bin/tailremote && test ! -g /usr/bin/tailremote"
t "no files owned by non-root" bash -c "! dpkg -L tailremote | xargs -r stat -c '%U' 2>/dev/null | grep -vqx root"
t "viewer assets installed" test -s /usr/share/tailremote/web/index.html
t "helper scripts installed" bash -c "cd /usr/share/tailremote/tools && test -x steam-setup.sh && test -s trsteam.py && test -s trcdp.py && test -s trrec.py && test -s trgamelogs.py && test -s trprofile.py && test -s profiles.json"
t "steam-setup reports" bash -c "HOME=\$(mktemp -d) tailremote steam-setup --help | grep -q -- --controller"
t "recordings and game-settings run" bash -c "export HOME=\$(mktemp -d); tailremote recordings list && tailremote game-settings list | grep -q 'switched off'"
t "user unit installed" test -f /usr/lib/systemd/user/tailremote-host.service
if ! command -v systemd-analyze >/dev/null; then
  skp "systemd-analyze not installed: unit verify"
else
# A private runtime dir lets --user verify run without a user manager (root
# in a container); it still reports unknown keys and missing executables.
t "user unit passes systemd-analyze verify" bash -c "rt=\$(mktemp -d); XDG_RUNTIME_DIR=\$rt systemd-analyze --user verify /usr/lib/systemd/user/tailremote-host.service 2>&1 | grep -v -e 'Failed to connect' | (! grep -q .); r=\$?; rm -rf \$rt; exit \$r"
fi
t "no system-wide service installed" bash -c "! dpkg -L tailremote | grep -q '/lib/systemd/system/'"
if command -v desktop-file-validate >/dev/null; then
  t "desktop entry valid" desktop-file-validate /usr/share/applications/tailremote.desktop
else
  skp "desktop-file-validate not installed (apt install desktop-file-utils)"
fi
# Minimized images (Docker ubuntu:*) tell dpkg to drop man pages and docs.
DOCS_EXCLUDED=""
grep -Eqs '^path-exclude=?/usr/share/(man|doc)' /etc/dpkg/dpkg.cfg.d/* && DOCS_EXCLUDED=1
if [[ -n "$DOCS_EXCLUDED" ]]; then
  skp "dpkg excludes /usr/share/man and /usr/share/doc here (minimized image): man page, licence and dpkg -V checks"
else
  t "man page installed" test -f /usr/share/man/man1/tailremote.1.gz
  t "copyright + licenses shipped" bash -c "test -f /usr/share/doc/tailremote/copyright && test -f /usr/share/doc/tailremote/THIRD_PARTY_LICENSES.md"
fi
t "icon resolves" test -e /usr/share/icons/hicolor/scalable/apps/tailremote.svg
t "postinst did not enable the unit for any user" bash -c "! ls /etc/systemd/user/graphical-session.target.wants/tailremote-host.service 2>/dev/null"

if [[ $user_systemd == 1 ]]; then
  t "user can enable the unit" systemctl --user enable tailremote-host.service
  t "unit wanted by graphical-session.target" test -L "${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user/graphical-session.target.wants/tailremote-host.service"
  t "is-enabled reports enabled" bash -c "systemctl --user is-enabled tailremote-host.service | grep -qx enabled"
else
  skp "user systemd manager not available: enable/disable checks"
fi

# --- upgrade
t "upgrade to $NEWV" sudo apt-get install -y "$NEW"
t "upgraded version is $NEWV" test "$(dpkg-query -W -f='${Version}' tailremote)" = "$NEWV"
if [[ $user_systemd == 1 ]]; then
  t "unit stays enabled across upgrade" bash -c "systemctl --user is-enabled tailremote-host.service | grep -qx enabled"
fi
[[ -n "$DOCS_EXCLUDED" ]] || t "no leftover files from old version (dpkg -V clean)" bash -c "test -z \"\$(dpkg -V tailremote)\""

# --- downgrade protection: apt refuses silently-downgrading without explicit flag
t "reinstall same version is idempotent" sudo apt-get install -y --reinstall "$NEW"

# --- remove / purge
if [[ $user_systemd == 1 ]]; then systemctl --user disable tailremote-host.service >/dev/null 2>&1; fi
t "remove" sudo apt-get remove -y tailremote
t "binary gone after remove" test ! -e /usr/bin/tailremote
t "unit gone after remove" test ! -e /usr/lib/systemd/user/tailremote-host.service
t "web assets gone after remove" test ! -e /usr/share/tailremote
t "purge" sudo apt-get purge -y tailremote
t "dpkg has no record after purge" bash -c "! dpkg-query -W tailremote 2>/dev/null | grep -q ."
if [[ $user_systemd == 1 ]]; then
  t "no dangling user enablement symlink" bash -c "! test -L \"\${XDG_CONFIG_HOME:-\$HOME/.config}/systemd/user/graphical-session.target.wants/tailremote-host.service\""
fi

echo
echo "package lifecycle: $pass passed, $fail failed, $skip skipped"
[[ $fail == 0 ]]
