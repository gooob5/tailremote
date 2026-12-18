#!/usr/bin/env python3
"""Read or set Mutter's monitor layout over D-Bus (org.gnome.Mutter.DisplayConfig).

  mutter_layout.py get                 print the layout as JSON (normalized)
  mutter_layout.py set-test-layout     two monitors: offset, second rotated if supported
"""
import json
import sys

from gi.repository import Gio, GLib

BUS = "org.gnome.Mutter.DisplayConfig"
PATH = "/org/gnome/Mutter/DisplayConfig"


def proxy():
    return Gio.DBusProxy.new_for_bus_sync(Gio.BusType.SESSION, 0, None, BUS, PATH, BUS, None)


def state():
    serial, monitors, logical, props = proxy().call_sync("GetCurrentState", None, 0, 5000, None).unpack()
    current = {}
    for (conn, _v, _p, _s), modes, _mprops in monitors:
        for mode in modes:
            mode_id, _w, _h, _rate, _pref, _scales, mprops = mode
            if mprops.get("is-current"):
                current[conn] = mode_id
    lms = []
    for x, y, scale, transform, primary, mons, _p in logical:
        lms.append({
            "x": x, "y": y, "scale": round(scale, 4), "transform": transform, "primary": bool(primary),
            "monitors": sorted([[m[0], current.get(m[0], "")] for m in mons]),
        })
    lms.sort(key=lambda l: (l["monitors"][0][0]))
    layout = {"logical": lms, "layout-mode": props.get("layout-mode")}
    return serial, monitors, layout, bool(props.get("supports-changing-layout-mode"))


def apply(serial, lms, layout_mode=None):
    lm_v = [(l["x"], l["y"], l["scale"], l["transform"], l["primary"],
             [(c, m, {}) for c, m in l["monitors"]]) for l in lms]
    props = {}
    if layout_mode is not None:
        props["layout-mode"] = GLib.Variant("u", layout_mode)
    proxy().call_sync("ApplyMonitorsConfig",
                      GLib.Variant("(uua(iiduba(ssa{sv}))a{sv})", (serial, 1, lm_v, props)),
                      0, 5000, None)


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else "get"
    if cmd == "get":
        print(json.dumps(state()[2], sort_keys=True))
        return 0
    if cmd == "set-test-layout":
        serial, monitors, cur, can_set_mode = state()
        conns = sorted(m[0][0] for m in monitors)
        if len(conns) < 2:
            print("need two monitors", file=sys.stderr)
            return 1
        modes = {m[0][0]: next(md[0] for md in m[1] if md[6].get("is-current")) for m in monitors}
        a, b = conns[0], conns[1]
        for transform in (1, 0):  # rotated if the backend supports it
            lms = [
                {"x": 0, "y": 0, "scale": 1.0, "transform": 0, "primary": False, "monitors": [[a, modes[a]]]},
                {"x": 1280, "y": 0, "scale": 1.0, "transform": transform, "primary": True,
                 "monitors": [[b, modes[b]]]},
            ]
            try:
                apply(serial, lms, cur.get("layout-mode") if can_set_mode else None)
                print("transform", transform)
                return 0
            except GLib.Error as e:
                print("apply failed (transform %d): %s" % (transform, e.message), file=sys.stderr)
                serial = state()[0]
        return 1
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())
