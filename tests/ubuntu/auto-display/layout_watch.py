#!/usr/bin/env python3
"""Print every Mutter monitor-layout change with a timestamp, until Ctrl-C.

Run it in the desktop session while a viewer connects, resizes and leaves
(for the automatic virtual display). Each line lists the logical monitors
that are ON, as connector@x,y scale transform. Real monitors that switch
back on for a moment, or a wrong rotation in between, show up here.

  python3 layout_watch.py | tee layout-watch.log
"""
import sys
import time

from gi.repository import Gio, GLib

BUS = "org.gnome.Mutter.DisplayConfig"
PATH = "/org/gnome/Mutter/DisplayConfig"
proxy = Gio.DBusProxy.new_for_bus_sync(Gio.BusType.SESSION, 0, None, BUS, PATH, BUS, None)
t0 = time.time()
last = None


def snap():
    _serial, monitors, logical, _props = proxy.call_sync("GetCurrentState", None, 0, 5000, None).unpack()
    modes = {}
    for (conn, _v, _p, _s), mlist, _mp in monitors:
        for m in mlist:
            if m[6].get("is-current"):
                modes[conn] = m[0]
    parts = []
    for x, y, scale, transform, primary, mons, _p in logical:
        names = "+".join("%s[%s]" % (m[0], modes.get(m[0], "?")) for m in mons)
        parts.append("%s@%d,%d x%.2f t%d%s" % (names, x, y, scale, transform, " primary" if primary else ""))
    return " | ".join(parts)


def show(*_args):
    global last
    try:
        s = snap()
    except GLib.Error as e:  # the shell went away
        print("%7.2f GetCurrentState failed: %s" % (time.time() - t0, e.message), flush=True)
        return
    print("%7.2f %s" % (time.time() - t0, s if s != last else "(unchanged)"), flush=True)
    last = s


proxy.connect("g-signal", show)
show()
try:
    GLib.MainLoop().run()
except KeyboardInterrupt:
    sys.exit(0)
