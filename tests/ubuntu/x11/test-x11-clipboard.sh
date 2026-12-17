#!/usr/bin/env bash
# X11 clipboard interop: `tailremote copy` owns CLIPBOARD (direct and INCR
# transfers) and a GTK client reads it; GTK sets CLIPBOARD and the host's
# /api/clipboard reads it back is covered by the browser e2e.
#
#   tests/ubuntu/run-in-x11.sh --wm openbox -- tests/ubuntu/x11/test-x11-clipboard.sh /path/to/tailremote
set -uo pipefail
BIN="${1:?tailremote binary}"
export TAILREMOTE_BACKEND=x11
fail=0
cliptext() {
  timeout 5 python3 - <<'PY' 2>/dev/null
import gi
gi.require_version("Gtk", "3.0")
from gi.repository import Gtk, Gdk
t = Gtk.Clipboard.get_default(Gdk.Display.get_default()).wait_for_text() or ""
import hashlib, sys
sys.stdout.write("%d %s" % (len(t.encode()), hashlib.sha256(t.encode()).hexdigest()))
PY
}
expect() { # name, data-file
  local want; want="$(wc -c <"$2" | tr -d ' ') $(sha256sum "$2" | cut -d' ' -f1)"
  if timeout 10 "$BIN" copy <"$2"; then :; else echo "FAIL - $1: copy exited $?"; fail=1; return; fi
  local got; got="$(cliptext)"
  if [[ "$got" == "$want" ]]; then echo "ok - $1 ($want)"; else echo "FAIL - $1: got '$got' want '$want'"; fail=1; fi
}
tmp="$(mktemp -d)"; trap 'pkill -f "$BIN copy" 2>/dev/null; rm -rf "$tmp"' EXIT
printf 'héllo x11 ✓' >"$tmp/small"; expect "small UTF-8 text" "$tmp/small"
seq 1 200000 >"$tmp/big"; expect "1.2 MB text via INCR" "$tmp/big"
printf '' >"$tmp/empty"; expect "empty text" "$tmp/empty"
# Ownership hand-over: a new copy replaces the previous owner process.
before=$(pgrep -fc "$BIN copy")
printf 'second' >"$tmp/s2"; expect "replacement copy" "$tmp/s2"
sleep 1
after=$(pgrep -fc "$BIN copy")
if (( after <= before )); then echo "ok - previous owner exits on SelectionClear ($before -> $after)"; else echo "FAIL - owner processes accumulate ($before -> $after)"; fail=1; fi
exit $fail
