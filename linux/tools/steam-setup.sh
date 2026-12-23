#!/bin/sh
# tailremote steam-setup: the two one-time steps that game streaming to a Steam Deck can use on this PC.
#
#   tailremote steam-setup                 explain each step and ask
#   tailremote steam-setup --yes           do both without asking (sudo may still ask for your password)
#   tailremote steam-setup --controller    only the controller step
#   tailremote steam-setup --questions     only the launch questions step
#   tailremote steam-setup --status        show what is set up, and the files it wrote; change nothing
set -eu

VHCI=/sys/devices/platform/vhci_hcd.0
RULE=/etc/udev/rules.d/70-tailremote-vhci.rules
UINPUT=/etc/udev/rules.d/70-tailremote-uinput.rules
LOAD=/etc/modules-load.d/tailremote-vhci.conf
FLAG=.cef-enable-remote-debugging

steam_dirs() {
  for d in "$HOME/.steam/steam" "$HOME/.local/share/Steam" "$HOME/snap/steam/common/.local/share/Steam" \
           "$HOME/.var/app/com.valvesoftware.Steam/.local/share/Steam"; do
    if [ -d "$d/steamapps" ] || [ -d "$d/config" ]; then readlink -f "$d"; fi
  done | sort -u
}
has_steam() { [ -n "$(steam_dirs)" ]; }
has_controller() { [ -w "$VHCI/attach" ] && [ -w "$VHCI/detach" ]; }
has_uinput() { [ -w /dev/uinput ]; }
has_questions() {
  has_steam || return 1
  while IFS= read -r d; do
    [ -e "$d/$FLAG" ] || return 1
  done <<LIST
$(steam_dirs)
LIST
}
yn() { if "$1"; then echo yes; else echo no; fi; }
flag() { if "$1"; then echo 0; else echo 1; fi; }
status() {
  echo "Steam found:                    $(yn has_steam)"
  echo "Steam Deck controller:          $(yn has_controller)"
  echo "Other controllers:              $(yn has_uinput)"
  echo "Launch questions on the Deck:   $(yn has_questions)"
  files="$(
    for f in "$RULE" "$UINPUT" "$LOAD"; do if [ -e "$f" ]; then echo "  $f (needs sudo)"; fi; done
    steam_dirs | while IFS= read -r d; do if [ -e "$d/$FLAG" ]; then echo "  $d/$FLAG (Decky Loader uses it too)"; fi; done
  )"
  if [ -n "$files" ]; then printf '\n%s\n%s\n' "To take the steps back, delete these files, then restart the PC:" "$files"; fi
}
ask() {
  [ "$YES" = 1 ] && return 0
  if ! ( : </dev/tty ) 2>/dev/null; then
    echo "No terminal to ask on: run 'tailremote steam-setup' later, or use --yes."
    return 1
  fi
  printf '%s [Y/n] ' "$1" >/dev/tty
  read -r a </dev/tty || return 1
  case "$a" in ''|y|Y|yes|Yes) return 0 ;; *) return 1 ;; esac
}

controller() {
  if has_controller && has_uinput; then echo "Controllers: already set up."; return 0; fi
  cat <<TXT

Controllers (needs sudo once)
  Games see the real Steam Deck controller: trackpads, gyro, back buttons, rumble.
  This loads the kernel's virtual USB module (vhci-hcd) at start-up and lets your
  user ($WHO), and nobody else, plug virtual controllers into it. Programs you run
  could then also create virtual USB devices. Without this step the Deck's controls
  arrive as an Xbox 360 controller.
TXT
  ask "Set up controllers?" || { echo "Skipped."; return 0; }
  # shellcheck disable=SC2016
  sudo sh -ec '
    who=$1 rule=$2 load=$3 vhci=$4 uinput=$5 want_uinput=$6 want_vhci=$7
    if [ "$want_vhci" = 1 ]; then
      if ! modprobe vhci-hcd; then
        echo "This kernel has no vhci-hcd module. On Ubuntu: sudo apt install linux-modules-extra-$(uname -r)" >&2
        exit 1
      fi
      echo vhci-hcd > "$load"
      printf "%s\n" "# Written by: tailremote steam-setup" \
        "ACTION==\"add|bind\", SUBSYSTEM==\"platform\", KERNEL==\"vhci_hcd.0\", RUN+=\"/bin/sh -c '\''chown $who /sys%p/attach /sys%p/detach; chmod 0600 /sys%p/attach /sys%p/detach'\''\"" > "$rule"
      chmod 644 "$load" "$rule"
      chown "$who" "$vhci/attach" "$vhci/detach"
      chmod 0600 "$vhci/attach" "$vhci/detach"
    fi
    if [ "$want_uinput" = 1 ]; then
      modprobe uinput || true
      printf "%s\n" "# Written by: tailremote steam-setup" \
        "KERNEL==\"uinput\", SUBSYSTEM==\"misc\", TAG+=\"uaccess\", OPTIONS+=\"static_node=uinput\"" > "$uinput"
      chmod 644 "$uinput"
    fi
    udevadm control --reload
    if [ "$want_uinput" = 1 ]; then udevadm trigger --name-match=uinput; udevadm settle -t 5 || true; fi
  ' sh "$WHO" "$RULE" "$LOAD" "$VHCI" "$UINPUT" "$(flag has_uinput)" "$(flag has_controller)" \
    || { echo "Controllers were not set up." >&2; return 1; }
  if has_controller && has_uinput; then echo "Controllers: ready."; else echo "Controllers: set up; restart the PC to finish."; fi
}

questions() {
  if ! has_steam; then echo "Launch questions: Steam was not found for this user; run this again after installing Steam."; return 0; fi
  if has_questions; then echo "Launch questions: already set up."; return 0; fi
  cat <<TXT

Steam's launch questions on the Deck
  Launch options, licence agreements and cloud conflicts are shown and answered on
  the Deck. This turns on Steam's own debugging port on this PC (127.0.0.1:8080, the
  one Decky Loader uses): any program running on this PC can then control Steam.
  Without it, TailRemote shows this PC's screen when Steam asks something.
TXT
  ask "Turn it on?" || { echo "Skipped."; return 0; }
  steam_dirs | while IFS= read -r d; do : >> "$d/$FLAG"; done
  echo "Launch questions: on after Steam's next restart."
}

YES=0 DO=all
for a in "$@"; do
  case "$a" in
    --yes|-y) YES=1 ;;
    --controller) DO=controller ;;
    --questions) DO=questions ;;
    --status) DO=status ;;
    -h|--help) sed -n '2,8s/^# \{0,1\}//p' "$0"; exit 0 ;;
    *) echo "Unknown option: $a (try --help)" >&2; exit 2 ;;
  esac
done
[ "$(id -u)" -ne 0 ] || { echo "Run this as your normal user; it uses sudo where needed." >&2; exit 1; }
WHO="$(id -un)"
case "$WHO" in *[!A-Za-z0-9._-]*|-*|'') echo "Unsupported user name '$WHO'." >&2; exit 1 ;; esac
case "$DO" in
  status) status ;;
  controller) controller ;;
  questions) questions ;;
  all) rc=0; controller || rc=1; questions || rc=1; exit $rc ;;
esac
